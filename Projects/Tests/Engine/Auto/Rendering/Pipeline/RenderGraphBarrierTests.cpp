/// @file    RenderGraphBarrierTests.cpp
/// @brief   計画 (RenderGraphPlanner) がパスごとに作るバリアの並びを、申告から GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
/// @note 並びの中身 (種類・資源・面・前後の使い方)、読み → 読みの省略、面ごとの切り替え (色だけ・深度だけを読むパス)、領域の引き継ぎの順序、加速構造の同期の数、グラフの最後の受け渡しを固定する。
/// @note キューの割り当て (非同期コンピュートの区間・描画キューが待つ位置・重ねる実行順・受け渡しのバリア・区間の資源の寿命) も固定する。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {

using renderer::GraphBarrierKind;
using renderer::GraphQueue;
using renderer::GraphResourcePlane;
using renderer::GraphResourceUse;
using renderer::RenderGraphBarrier;
using renderer::RenderGraphDeclaration;
using renderer::RenderGraphExecutionReport;
using renderer::RenderGraphPlanner;
using renderer::RenderGraphResourceDesc;
using renderer::RenderGraphResourceKind;
using renderer::RenderResourceAccessPurpose;
using renderer::RenderResourceUsage;

/// @brief グラフが持ち、ヒープへ置く描画先 (色 1 面と深度)。
RenderGraphResourceDesc TransientTarget()
{
    RenderGraphResourceDesc desc{RenderGraphResourceKind::RenderTarget, 64, 64, renderer::Format::RGBA16F, 1, true, false, true};
    return desc;
}

/// @brief グラフが持ち、ヒープへ置くテクスチャ (コンピュートが書く)。
RenderGraphResourceDesc TransientTexture()
{
    RenderGraphResourceDesc desc{RenderGraphResourceKind::Texture, 64, 64, renderer::Format::RGBA16F, 1, false, false, true};
    return desc;
}

/// @brief グラフが持ち、ヒープへ置く深度だけの描画先 (色の面を持たない)。
RenderGraphResourceDesc TransientDepthTarget()
{
    RenderGraphResourceDesc desc = TransientTarget();
    desc.colorCount = 0;
    return desc;
}

/// @brief グラフの外から取り込む描画先 (出力先)。
RenderGraphResourceDesc ImportedTarget()
{
    RenderGraphResourceDesc desc{RenderGraphResourceKind::RenderTarget, 64, 64, renderer::Format::RGBA8, 1, false, true, false};
    desc.owned = false;
    return desc;
}

/// @brief 外から取り込む加速構造。ヒープへ置かない。
RenderGraphResourceDesc ImportedAcceleration()
{
    RenderGraphResourceDesc desc{RenderGraphResourceKind::AccelerationStructure, 0, 0, renderer::Format::RGBA16F, 0, false, true, false};
    desc.byteSize = 4096;
    desc.owned = false;
    desc.allowAliasing = false;
    return desc;
}

/// @brief 計画して結果を返す。失敗したらテストを止める。
RenderGraphExecutionReport PlanOf(const RenderGraphDeclaration& declaration)
{
    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    EXPECT_TRUE(planner.Plan(declaration, report));
    return report;
}

/// @return 寿命の一覧での資源の添字。無ければ NO_RESOURCE。
uint32_t IndexOf(const RenderGraphExecutionReport& report, std::string_view name)
{
    for (uint32_t index = 0; index < report.lifetimes.size(); ++index) {
        if (report.lifetimes[index].name == name) {
            return index;
        }
    }
    return RenderGraphBarrier::NO_RESOURCE;
}

/// @return 宣言の添字 passIndex のパスの直前に出すバリア。
const std::vector<RenderGraphBarrier>& BarriersOf(const RenderGraphExecutionReport& report, size_t passIndex)
{
    return report.passBarriers.at(passIndex);
}

/// @return 資源 resource の面 plane を指すバリアの並び (パスの並びの中の順)。
std::vector<RenderGraphBarrier> BarriersOfPlane(const std::vector<RenderGraphBarrier>& barriers, uint32_t resource,
    GraphResourcePlane plane)
{
    std::vector<RenderGraphBarrier> found;
    std::copy_if(barriers.begin(), barriers.end(), std::back_inserter(found),
        [&](const RenderGraphBarrier& barrier) { return barrier.resource == resource && barrier.plane == plane; });
    return found;
}

/// @return 種類 kind のバリアの数。
size_t CountKind(const std::vector<RenderGraphBarrier>& barriers, GraphBarrierKind kind)
{
    return static_cast<size_t>(std::count_if(barriers.begin(), barriers.end(),
        [kind](const RenderGraphBarrier& barrier) { return barrier.kind == kind; }));
}

/// @return 計画全体 (パスごとの並びと最後の並び) にある種類 kind のバリアの数。
size_t CountKindInPlan(const RenderGraphExecutionReport& report, GraphBarrierKind kind)
{
    size_t count = CountKind(report.exitBarriers, kind);
    for (const auto& barriers : report.passBarriers) {
        count += CountKind(barriers, kind);
    }
    return count;
}

/// @return 実行順でのパスの名前の並び。
std::vector<std::string> OrderNames(const RenderGraphDeclaration& declaration, const RenderGraphExecutionReport& report)
{
    std::vector<std::string> names;
    for (const size_t passIndex : report.executionOrder) {
        names.push_back(declaration.Passes()[passIndex].name);
    }
    return names;
}

/// @brief AO を非同期コンピュートで走らせる形のグラフ。GBuffer → (影) → AO → 深度のコピー → ライティング。
/// @param[in] aoQueue AO が望むキュー。
/// @note 登録順は GBuffer・影・AO・深度のコピー・ライティング。影は AO と依存が無く、深度のコピーは AO と同じ GBuffer を読むだけ。ライティングは AO を読む。
RenderGraphDeclaration AsyncAoGraph(GraphQueue aoQueue)
{
    using U = RenderResourceUsage;
    using P = RenderResourceAccessPurpose;
    using Accesses = std::vector<renderer::RenderResourceAccess>;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("GBuffer", TransientTarget());
    declaration.DeclareResource("Shadow", TransientDepthTarget());
    declaration.DeclareResource("AoRaw", TransientTexture());
    declaration.DeclareResource("Ao", TransientTexture());
    declaration.DeclareResource("Depth", TransientDepthTarget());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("GBuffer", Accesses{{"GBuffer", U::Write}}, [] {});
    declaration.AddPass("Shadow", Accesses{{"Shadow", U::Write}}, [] {});
    declaration.AddPass("AO", Accesses{{"GBuffer", U::Read}, {"AoRaw", U::Write}, {"Ao", U::Write}}, [] {}, true, aoQueue);
    declaration.AddPass("DepthCopy", Accesses{{"GBuffer", U::Read, P::DEPTH_READ}, {"Depth", U::Write}}, [] {});
    declaration.AddPass("Lighting", Accesses{{"GBuffer", U::Read}, {"Ao", U::Read}, {"Shadow", U::Read}, {"Depth", U::Read},
        {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});
    return declaration;
}

/// @brief 非同期コンピュートを使える計画器で計画する。
RenderGraphExecutionReport PlanWithAsyncCompute(const RenderGraphDeclaration& declaration, bool available)
{
    RenderGraphPlanner planner;
    planner.SetAsyncComputeQueue(available);
    RenderGraphExecutionReport report;
    EXPECT_TRUE(planner.Plan(declaration, report));
    return report;
}

/// @return 計画の文字列 (Describe)。
std::string DescribeWithAsyncCompute(const RenderGraphDeclaration& declaration, bool available)
{
    RenderGraphPlanner planner;
    planner.SetAsyncComputeQueue(available);
    RenderGraphExecutionReport report;
    EXPECT_TRUE(planner.Plan(declaration, report));
    return planner.Describe(declaration, report);
}

/// @return ヒープ上の領域 [heapOffset, heapOffset + placedBytes) が重なるか。
bool SharesRegion(const renderer::RenderGraphResourceLifetime& a, const renderer::RenderGraphResourceLifetime& b)
{
    return a.heapIndex >= 0 && a.heapIndex == b.heapIndex && a.heapOffset < b.heapOffset + b.placedBytes
        && b.heapOffset < a.heapOffset + a.placedBytes;
}

} // namespace

class RenderGraphBarrierTest : public testkit::Fixture {};

/// @brief 描く → 読む → 合成する、の 3 パスで、各パスの直前のバリアの並びが申告どおりになる。
TEST_F(RenderGraphBarrierTest, PassBarriersFollowTheDeclarations)
{
    using U = RenderResourceUsage;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("HDR", TransientTarget());
    declaration.DeclareResource("Bloom", TransientTexture());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("Geometry", {{"HDR", U::Write}}, [] {});
    declaration.AddPass("Bloom", {{"HDR", U::Read}, {"Bloom", U::Write}}, [] {});
    declaration.AddPass("Composite", {{"HDR", U::Read}, {"Bloom", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanOf(declaration);
    const uint32_t hdr = IndexOf(report, "HDR");
    const uint32_t bloom = IndexOf(report, "Bloom");
    const uint32_t output = IndexOf(report, "Output");

    // Geometry: 色と深度の面ごとに、ヒープの領域を引き継ぎ、UNDEFINED から描画先へ切り替えて中身を捨てる。
    const GraphResourcePlane depth = GraphResourcePlane::DEPTH;
    const std::vector<RenderGraphBarrier> geometry{
        {GraphBarrierKind::ALIASING, hdr, GraphResourceUse::UNDEFINED, GraphResourceUse::UNDEFINED},
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::UNDEFINED, GraphResourceUse::RENDER_TARGET},
        {GraphBarrierKind::DISCARD, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::RENDER_TARGET},
        {GraphBarrierKind::ALIASING, hdr, GraphResourceUse::UNDEFINED, GraphResourceUse::UNDEFINED, depth},
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::UNDEFINED, GraphResourceUse::RENDER_TARGET, depth},
        {GraphBarrierKind::DISCARD, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::RENDER_TARGET, depth}};
    EXPECT_EQ(BarriersOf(report, 0), geometry);
    // Bloom: 面を選ばない読みなので、HDR の色と深度を両方とも読み取りへ。Bloom は領域を引き継いで UAV へ。テクスチャ (UAV) の最初の使用は Discard しない。
    const std::vector<RenderGraphBarrier> bloomPass{
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ},
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ, depth},
        {GraphBarrierKind::ALIASING, bloom, GraphResourceUse::UNDEFINED, GraphResourceUse::UNDEFINED},
        {GraphBarrierKind::TRANSITION, bloom, GraphResourceUse::UNDEFINED, GraphResourceUse::UNORDERED_ACCESS}};
    EXPECT_EQ(BarriersOf(report, 1), bloomPass);
    // Composite: HDR は読み → 読みなので切り替えない。取り込んだ出力先はグラフの外の状態から描画先へ。
    const std::vector<RenderGraphBarrier> composite{
        {GraphBarrierKind::TRANSITION, bloom, GraphResourceUse::UNORDERED_ACCESS, GraphResourceUse::SHADER_READ},
        {GraphBarrierKind::TRANSITION, output, GraphResourceUse::EXTERNAL, GraphResourceUse::RENDER_TARGET}};
    EXPECT_EQ(BarriersOf(report, 2), composite);
    // 最後: 取り込んだ出力先だけをグラフの外へ返す。共有ヒープの一時資源は寿命が終わるので返さない。
    const std::vector<RenderGraphBarrier> exit{
        {GraphBarrierKind::TRANSITION, output, GraphResourceUse::RENDER_TARGET, GraphResourceUse::EXTERNAL}};
    EXPECT_EQ(report.exitBarriers, exit);
}

/// @brief 同じ資源を続けて読むパスの間には、切り替えを出さない。
TEST_F(RenderGraphBarrierTest, ReadAfterReadEmitsNoTransition)
{
    using U = RenderResourceUsage;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("HDR", TransientTarget());
    declaration.DeclareResource("A", TransientTexture());
    declaration.DeclareResource("B", TransientTexture());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("Geometry", {{"HDR", U::Write}}, [] {});
    declaration.AddPass("ReadA", {{"HDR", U::Read}, {"A", U::Write}}, [] {});
    declaration.AddPass("ReadB", {{"HDR", U::Read}, {"B", U::Write}}, [] {});
    declaration.AddPass("Composite", {{"HDR", U::Read}, {"A", U::Read}, {"B", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanOf(declaration);
    const uint32_t hdr = IndexOf(report, "HDR");
    size_t hdrToRead = 0;
    for (const auto& barriers : report.passBarriers) {
        for (const RenderGraphBarrier& barrier : barriers) {
            const bool hdrRead = barrier.resource == hdr && barrier.kind == GraphBarrierKind::TRANSITION
                && barrier.after == GraphResourceUse::SHADER_READ;
            hdrToRead += hdrRead ? 1 : 0;
        }
    }
    // 3 つのパスが読むが、読み取りへの切り替えは最初の 1 回だけ (色と深度の面で 1 本ずつ)。
    EXPECT_EQ(hdrToRead, 2u);
    for (const RenderGraphBarrier& barrier : report.passBarriers.at(2)) {
        EXPECT_NE(barrier.resource, hdr) << "2 つ目の読みのパスに HDR の切り替えがある";
    }
}

/// @brief 同じ領域を使い回す資源は、前の持ち主の最後の使用 → 領域の引き継ぎ → 中身の破棄 → 新しい持ち主の最初の使用、の順に並ぶ。
TEST_F(RenderGraphBarrierTest, AliasingFollowsThePreviousOwnersLastUse)
{
    using U = RenderResourceUsage;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("First", TransientTarget());
    declaration.DeclareResource("Second", TransientTarget());
    declaration.DeclareResource("Middle", TransientTexture());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("WriteFirst", {{"First", U::Write}}, [] {});
    declaration.AddPass("ReadFirst", {{"First", U::Read}, {"Middle", U::Write}}, [] {});
    declaration.AddPass("WriteSecond", {{"Middle", U::Read}, {"Second", U::Write}}, [] {});
    declaration.AddPass("Composite", {{"Second", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanOf(declaration);
    const auto& first = report.lifetimes.at(IndexOf(report, "First"));
    const auto& second = report.lifetimes.at(IndexOf(report, "Second"));
    // 前提: 寿命が重ならず形が同じ 2 つの描画先は、同じヒープの同じ位置に置かれる。
    ASSERT_EQ(first.heapIndex, second.heapIndex);
    ASSERT_EQ(first.heapOffset, second.heapOffset);
    ASSERT_LT(first.lastPass, second.firstPass);

    // Second の引き継ぎは、First を最後に使うパス (ReadFirst) より後のパス (WriteSecond) の直前にある。
    const uint32_t secondIndex = IndexOf(report, "Second");
    const auto& barriers = BarriersOf(report, 2);
    const auto at = [&](GraphBarrierKind kind) {
        return std::find_if(barriers.begin(), barriers.end(), [&](const RenderGraphBarrier& barrier) {
            return barrier.kind == kind && barrier.resource == secondIndex;
        });
    };
    const auto aliasing = at(GraphBarrierKind::ALIASING);
    const auto transition = at(GraphBarrierKind::TRANSITION);
    const auto discard = at(GraphBarrierKind::DISCARD);
    ASSERT_NE(aliasing, barriers.end());
    ASSERT_NE(transition, barriers.end());
    ASSERT_NE(discard, barriers.end());
    EXPECT_LT(aliasing, transition);
    EXPECT_LT(transition, discard);
    EXPECT_EQ(transition->before, GraphResourceUse::UNDEFINED);
    EXPECT_EQ(transition->after, GraphResourceUse::RENDER_TARGET);
    // ReadFirst より前のパスに Second のバリアは無い。
    for (size_t passIndex = 0; passIndex < 2; ++passIndex) {
        for (const RenderGraphBarrier& barrier : BarriersOf(report, passIndex)) {
            EXPECT_NE(barrier.resource, secondIndex);
        }
    }
}

/// @brief BLAS を 2 つ構築 → TLAS を構築 → レイを飛ばす、で、構築の完了待ちは読むパスごとに同期 1 本だけ。加速構造の遷移は出さない。
TEST_F(RenderGraphBarrierTest, AccelerationStructureSyncIsASingleBarrierPerReader)
{
    using U = RenderResourceUsage;
    using P = RenderResourceAccessPurpose;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("Blas0", ImportedAcceleration());
    declaration.DeclareResource("Blas1", ImportedAcceleration());
    declaration.DeclareResource("Tlas", ImportedAcceleration());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("BuildBlas", {{"Blas0", U::Write, P::AS_WRITE}, {"Blas1", U::Write, P::AS_WRITE}}, [] {}, false);
    declaration.AddPass("BuildTlas", {{"Blas0", U::Read, P::BUILD_INPUT}, {"Blas1", U::Read, P::BUILD_INPUT},
        {"Tlas", U::Write, P::AS_WRITE}}, [] {}, false);
    declaration.AddPass("Trace", {{"Tlas", U::Read, P::TRACE_READ}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanOf(declaration);
    EXPECT_EQ(CountKind(BarriersOf(report, 0), GraphBarrierKind::AS_SYNC), 0u);
    EXPECT_EQ(CountKind(BarriersOf(report, 1), GraphBarrierKind::AS_SYNC), 1u) << "BLAS 2 つの構築を 1 本で待つ";
    EXPECT_EQ(CountKind(BarriersOf(report, 2), GraphBarrierKind::AS_SYNC), 1u);
    EXPECT_EQ(CountKind(report.exitBarriers, GraphBarrierKind::AS_SYNC), 0u) << "読むパスが同期済み";
    // 加速構造はレイアウトを持たないので、切り替えも領域の引き継ぎも並べない。
    for (const char* name : {"Blas0", "Blas1", "Tlas"}) {
        const uint32_t index = IndexOf(report, name);
        for (const auto& barriers : report.passBarriers) {
            for (const RenderGraphBarrier& barrier : barriers) {
                EXPECT_NE(barrier.resource, index) << name;
            }
        }
    }
}

/// @brief 構成テキストに、パスごとのバリアの並びが実行順の位置で出る。
TEST_F(RenderGraphBarrierTest, DescriptionListsThePlannedBarriers)
{
    using U = RenderResourceUsage;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("HDR", TransientTarget());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("Geometry", {{"HDR", U::Write}}, [] {});
    declaration.AddPass("Composite", {{"HDR", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    ASSERT_TRUE(planner.Plan(declaration, report));
    const std::string text = planner.Describe(declaration, report);
    // 深度の面は資源名に ".depth" を付けて書く。
    EXPECT_NE(text.find("barriers 0 A:HDR T:HDR:UNDEFINED>RENDER_TARGET D:HDR A:HDR.depth T:HDR.depth:UNDEFINED>RENDER_TARGET D:HDR.depth\n"),
        std::string::npos) << text;
    EXPECT_NE(text.find("barriers 1 T:HDR:RENDER_TARGET>SHADER_READ T:HDR.depth:RENDER_TARGET>SHADER_READ T:Output:EXTERNAL>RENDER_TARGET\n"),
        std::string::npos) << text;
    EXPECT_NE(text.find("exit T:Output:RENDER_TARGET>EXTERNAL\n"), std::string::npos) << text;
}

/// @brief 描画先の色だけを読むパスの前後で深度の面を切り替えず、深度だけを読むパスの前後で色の面を切り替えない。
TEST_F(RenderGraphBarrierTest, PlaneReadsSwitchOnlyTheReadPlane)
{
    using U = RenderResourceUsage;
    using P = RenderResourceAccessPurpose;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("HDR", TransientTarget());
    declaration.DeclareResource("Bloom", TransientTexture());
    declaration.DeclareResource("DepthCopy", TransientDepthTarget());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("Geometry", {{"HDR", U::Write}}, [] {});
    declaration.AddPass("Bloom", {{"HDR", U::Read, P::COLOR_READ}, {"Bloom", U::Write}}, [] {});
    declaration.AddPass("DepthCopy", {{"HDR", U::Read, P::DEPTH_READ}, {"DepthCopy", U::Write}}, [] {});
    declaration.AddPass("Decal", {{"DepthCopy", U::Read}, {"HDR", U::ReadWrite}}, [] {});
    declaration.AddPass("Composite", {{"HDR", U::Read, P::COLOR_READ}, {"Bloom", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanOf(declaration);
    const uint32_t hdr = IndexOf(report, "HDR");
    const uint32_t depthCopy = IndexOf(report, "DepthCopy");
    const auto color = GraphResourcePlane::COLOR;
    const auto depth = GraphResourcePlane::DEPTH;
    const auto transition = [&](GraphResourceUse before, GraphResourceUse after, GraphResourcePlane plane) {
        return std::vector<RenderGraphBarrier>{{GraphBarrierKind::TRANSITION, hdr, before, after, plane}};
    };
    // Bloom は色だけを読む: 色の面だけを読み取りへ切り替え、深度の面は描画先のまま。
    EXPECT_EQ(BarriersOfPlane(BarriersOf(report, 1), hdr, color),
        transition(GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ, color));
    EXPECT_TRUE(BarriersOfPlane(BarriersOf(report, 1), hdr, depth).empty()) << "色だけを読むパスで深度の面を切り替えた";
    // DepthCopy は深度だけを読む: 深度の面だけを読み取りへ。色の面は Bloom が残した読み取りのまま。
    EXPECT_TRUE(BarriersOfPlane(BarriersOf(report, 2), hdr, color).empty()) << "深度だけを読むパスで色の面を切り替えた";
    EXPECT_EQ(BarriersOfPlane(BarriersOf(report, 2), hdr, depth),
        transition(GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ, depth));
    // 深度だけの描画先には色の面のバリアを出さない。
    EXPECT_TRUE(BarriersOfPlane(BarriersOf(report, 2), depthCopy, color).empty());
    EXPECT_FALSE(BarriersOfPlane(BarriersOf(report, 2), depthCopy, depth).empty());
    // Decal は描画先として書く: 両方の面を描画先へ戻す。
    EXPECT_EQ(BarriersOfPlane(BarriersOf(report, 3), hdr, color),
        transition(GraphResourceUse::SHADER_READ, GraphResourceUse::RENDER_TARGET, color));
    EXPECT_EQ(BarriersOfPlane(BarriersOf(report, 3), hdr, depth),
        transition(GraphResourceUse::SHADER_READ, GraphResourceUse::RENDER_TARGET, depth));
    // Composite は色だけを読む: 深度の面は描画先のまま終わる。
    EXPECT_EQ(BarriersOfPlane(BarriersOf(report, 4), hdr, color),
        transition(GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ, color));
    EXPECT_TRUE(BarriersOfPlane(BarriersOf(report, 4), hdr, depth).empty());
}

/// @brief 同じパスが色だけと深度だけを別々に読むと、両方の面を読み取りへ切り替える。読みと書きが重なる面は書く使い方になる。
TEST_F(RenderGraphBarrierTest, PlaneReadsOfOnePassAreMergedPerPlane)
{
    using U = RenderResourceUsage;
    using P = RenderResourceAccessPurpose;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("HDR", TransientTarget());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("Geometry", {{"HDR", U::Write}}, [] {});
    declaration.AddPass("Both", {{"HDR", U::Read, P::COLOR_READ}, {"HDR", U::Read, P::DEPTH_READ}}, [] {}, false);
    declaration.AddPass("Overwrite", {{"HDR", U::Read, P::DEPTH_READ}, {"HDR", U::Write}}, [] {}, false);
    declaration.AddPass("Composite", {{"HDR", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanOf(declaration);
    const uint32_t hdr = IndexOf(report, "HDR");
    const std::vector<RenderGraphBarrier> both{
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ},
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ, GraphResourcePlane::DEPTH}};
    EXPECT_EQ(BarriersOf(report, 1), both);
    const std::vector<RenderGraphBarrier> overwrite{
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::SHADER_READ, GraphResourceUse::RENDER_TARGET},
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::SHADER_READ, GraphResourceUse::RENDER_TARGET, GraphResourcePlane::DEPTH}};
    EXPECT_EQ(BarriersOf(report, 2), overwrite);
}

/// @brief 取り込んだ描画先の面は、触った面だけをグラフの最後に外の状態へ返す。
TEST_F(RenderGraphBarrierTest, ExitReturnsOnlyTheTouchedPlanes)
{
    using U = RenderResourceUsage;
    using P = RenderResourceAccessPurpose;
    RenderGraphResourceDesc importedWithDepth = ImportedTarget();
    importedWithDepth.withDepth = true;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("Atlas", importedWithDepth);
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("Shade", {{"Atlas", U::Read, P::COLOR_READ}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanOf(declaration);
    const uint32_t atlas = IndexOf(report, "Atlas");
    EXPECT_EQ(BarriersOfPlane(report.exitBarriers, atlas, GraphResourcePlane::COLOR).size(), 1u);
    EXPECT_TRUE(BarriersOfPlane(report.exitBarriers, atlas, GraphResourcePlane::DEPTH).empty()) << "触っていない深度の面を返した";
}

/// @brief 面を選ぶ読み (COLOR_READ・DEPTH_READ) は、描画先の読みにだけ使える。
TEST_F(RenderGraphBarrierTest, PlanePurposesAreOnlyForReadingTargets)
{
    using renderer::IsGraphAccessAllowed;
    using U = RenderResourceUsage;
    using P = RenderResourceAccessPurpose;
    static_assert(IsGraphAccessAllowed<renderer::RenderTargetTag>(U::Read, P::COLOR_READ));
    static_assert(IsGraphAccessAllowed<renderer::RenderTargetTag>(U::Read, P::DEPTH_READ));
    static_assert(!IsGraphAccessAllowed<renderer::RenderTargetTag>(U::Write, P::COLOR_READ));
    static_assert(!IsGraphAccessAllowed<renderer::RenderTargetTag>(U::ReadWrite, P::DEPTH_READ));
    static_assert(!IsGraphAccessAllowed<renderer::TextureTag>(U::Read, P::COLOR_READ));
    static_assert(!IsGraphAccessAllowed<renderer::BufferTag>(U::Read, P::DEPTH_READ));
    SUCCEED();
}

/// @brief 非同期コンピュートを望む AO はコンピュートキューで走り、AO を読むライティングの直前で描画キューが待つ。依存の無い影と深度のコピーは AO の後に並び、待たずに重なる。
TEST_F(RenderGraphBarrierTest, AsyncComputePassOverlapsIndependentGraphicsPasses)
{
    const RenderGraphDeclaration declaration = AsyncAoGraph(GraphQueue::ASYNC_COMPUTE);
    const RenderGraphExecutionReport report = PlanWithAsyncCompute(declaration, true);

    // AO は実行できるようになりしだい (GBuffer の後) 先に並べ、AO と依存の無い影を AO の後ろへ回す。
    EXPECT_EQ(OrderNames(declaration, report), (std::vector<std::string>{"GBuffer", "AO", "Shadow", "DepthCopy", "Lighting"}));
    EXPECT_EQ(report.passQueues.at(2), GraphQueue::ASYNC_COMPUTE);
    EXPECT_EQ(report.passQueues.at(1), GraphQueue::GRAPHICS);
    // 区間は AO だけ (位置 1)。描画キューはライティング (位置 4) の直前で待つ。
    const std::vector<renderer::RenderGraphQueueRun> runs{{GraphQueue::ASYNC_COMPUTE, 1, 1, 4}};
    EXPECT_EQ(report.queueRuns, runs);
    // 受け渡しは AO の直前、区間の終わりは影の直前、待ちはライティングの直前にだけ並ぶ。
    EXPECT_EQ(CountKind(BarriersOf(report, 2), GraphBarrierKind::QUEUE_BEGIN), 1u);
    EXPECT_EQ(BarriersOf(report, 1).front().kind, GraphBarrierKind::QUEUE_END);
    EXPECT_EQ(CountKind(BarriersOf(report, 1), GraphBarrierKind::QUEUE_WAIT), 0u);
    EXPECT_EQ(CountKind(BarriersOf(report, 3), GraphBarrierKind::QUEUE_WAIT), 0u) << "AO と同じ GBuffer を読むだけのパスで待った";
    EXPECT_EQ(BarriersOf(report, 4).front().kind, GraphBarrierKind::QUEUE_WAIT);
    EXPECT_EQ(BarriersOf(report, 4).front().queue, GraphQueue::ASYNC_COMPUTE);
}

/// @brief キューの受け渡しのフェンスは最小。続けて走る非同期のパスは 1 つの区間にまとめ、区間ごとに受け渡し・終わり・待ちを 1 回ずつ。
TEST_F(RenderGraphBarrierTest, ConsecutiveAsyncPassesShareOneHandOff)
{
    using U = RenderResourceUsage;
    using Accesses = std::vector<renderer::RenderResourceAccess>;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("GBuffer", TransientTarget());
    declaration.DeclareResource("AoRaw", TransientTexture());
    declaration.DeclareResource("Ao", TransientTexture());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("GBuffer", Accesses{{"GBuffer", U::Write}}, [] {});
    declaration.AddPass("AoRaw", Accesses{{"GBuffer", U::Read}, {"AoRaw", U::Write}}, [] {}, true, GraphQueue::ASYNC_COMPUTE);
    declaration.AddPass("AoBlur", Accesses{{"AoRaw", U::Read}, {"Ao", U::Write}}, [] {}, true, GraphQueue::ASYNC_COMPUTE);
    declaration.AddPass("Lighting", Accesses{{"GBuffer", U::Read}, {"Ao", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanWithAsyncCompute(declaration, true);
    ASSERT_EQ(report.queueRuns.size(), 1u);
    EXPECT_EQ(report.queueRuns[0].firstPass, 1u);
    EXPECT_EQ(report.queueRuns[0].lastPass, 2u);
    EXPECT_EQ(CountKindInPlan(report, GraphBarrierKind::QUEUE_BEGIN), 1u);
    EXPECT_EQ(CountKindInPlan(report, GraphBarrierKind::QUEUE_END), 1u);
    EXPECT_EQ(CountKindInPlan(report, GraphBarrierKind::QUEUE_WAIT), 1u);
    // 区間の中の切り替え (AoRaw を書いてから読む) はコンピュートキューで出し、コンピュートキューだけが読む状態にする。
    const uint32_t aoRaw = IndexOf(report, "AoRaw");
    const std::vector<RenderGraphBarrier> blur{
        {GraphBarrierKind::TRANSITION, aoRaw, GraphResourceUse::UNORDERED_ACCESS, GraphResourceUse::SHADER_READ,
            GraphResourcePlane::COLOR, GraphQueue::ASYNC_COMPUTE}};
    EXPECT_EQ(BarriersOf(report, 2), blur);
}

/// @brief コンピュートキューを使えない (または設定で切った) 計画は、すべて描画キューで、非同期を望まない計画と同じになる。
TEST_F(RenderGraphBarrierTest, UnavailableAsyncComputeKeepsTheGraphicsPlan)
{
    const RenderGraphDeclaration requested = AsyncAoGraph(GraphQueue::ASYNC_COMPUTE);
    const RenderGraphDeclaration graphicsOnly = AsyncAoGraph(GraphQueue::GRAPHICS);
    const RenderGraphExecutionReport report = PlanWithAsyncCompute(requested, false);

    for (const GraphQueue queue : report.passQueues) {
        EXPECT_EQ(queue, GraphQueue::GRAPHICS);
    }
    EXPECT_TRUE(report.queueRuns.empty());
    EXPECT_EQ(OrderNames(requested, report), (std::vector<std::string>{"GBuffer", "Shadow", "AO", "DepthCopy", "Lighting"}));
    EXPECT_EQ(CountKindInPlan(report, GraphBarrierKind::QUEUE_BEGIN), 0u);
    // 計画の文字列 (実行順・ヒープ配置・バリアの並び) は、非同期を望まないグラフと 1 文字も違わない。使えても望むパスが無ければ同じ。
    const std::string expected = DescribeWithAsyncCompute(graphicsOnly, false);
    EXPECT_EQ(DescribeWithAsyncCompute(requested, false), expected);
    EXPECT_EQ(DescribeWithAsyncCompute(graphicsOnly, true), expected);
}

/// @brief キューをまたぐ資源 (区間が触る資源) は、描画キューが区間の完了を待つまで、重なって走る描画キューのパスの一時資源と領域を共有しない。
TEST_F(RenderGraphBarrierTest, CrossQueueResourcesDoNotShareMemoryWhileOverlapping)
{
    const RenderGraphDeclaration declaration = AsyncAoGraph(GraphQueue::ASYNC_COMPUTE);
    const RenderGraphExecutionReport report = PlanWithAsyncCompute(declaration, true);
    const auto& lifetimes = report.lifetimes;
    const auto& aoRaw = lifetimes.at(IndexOf(report, "AoRaw"));
    const auto& ao = lifetimes.at(IndexOf(report, "Ao"));
    // AO の資源の寿命は、描画キューが待つライティング (位置 4) の手前まで延びる。
    EXPECT_GE(aoRaw.lastPass, 3);
    EXPECT_GE(ao.lastPass, 3);
    // 重なって走る影と深度のコピーの資源とは、同じ領域に置かない。
    for (const char* overlapping : {"Shadow", "Depth"}) {
        const auto& graphics = lifetimes.at(IndexOf(report, overlapping));
        EXPECT_FALSE(SharesRegion(aoRaw, graphics)) << overlapping;
        EXPECT_FALSE(SharesRegion(ao, graphics)) << overlapping;
    }
}

/// @brief 受け渡しのバリアは両側のキューで扱える。区間へ渡す面は描画キューの側で区間の使い方へ切り替えてから QUEUE_BEGIN、区間の結果は描画キューが待った後で読み取りへ切り替える。
/// @note 区間が読むだけの GBuffer は両方のキューが読める状態 (描画キューの読み取り) で渡し、重なって深度を読む描画キューのパスでは切り替えない。区間が書く AO は区間のキューの使い方にする。
TEST_F(RenderGraphBarrierTest, HandOffBarriersAreValidOnBothQueues)
{
    const RenderGraphDeclaration declaration = AsyncAoGraph(GraphQueue::ASYNC_COMPUTE);
    const RenderGraphExecutionReport report = PlanWithAsyncCompute(declaration, true);
    const uint32_t gbuffer = IndexOf(report, "GBuffer");
    const uint32_t aoRaw = IndexOf(report, "AoRaw");
    const uint32_t ao = IndexOf(report, "Ao");
    const GraphResourcePlane color = GraphResourcePlane::COLOR;
    const GraphResourcePlane depth = GraphResourcePlane::DEPTH;
    const GraphQueue compute = GraphQueue::ASYNC_COMPUTE;
    const auto barrier = [](GraphBarrierKind kind, uint32_t resource, GraphResourceUse before, GraphResourceUse after,
                             GraphResourcePlane plane, GraphQueue queue) {
        return RenderGraphBarrier{kind, resource, before, after, plane, queue};
    };

    // AO の直前: 描画キューで GBuffer を読み取りへ、AO の資源の領域を引き継いで UAV へ切り替え、最後に区間へ渡す。区間の側には何も残らない。
    const std::vector<RenderGraphBarrier> handOff{
        barrier(GraphBarrierKind::TRANSITION, gbuffer, GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ, color, GraphQueue::GRAPHICS),
        barrier(GraphBarrierKind::TRANSITION, gbuffer, GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ, depth, GraphQueue::GRAPHICS),
        barrier(GraphBarrierKind::ALIASING, ao, GraphResourceUse::UNDEFINED, GraphResourceUse::UNDEFINED, color, GraphQueue::GRAPHICS),
        barrier(GraphBarrierKind::TRANSITION, ao, GraphResourceUse::UNDEFINED, GraphResourceUse::UNORDERED_ACCESS, color, compute),
        barrier(GraphBarrierKind::ALIASING, aoRaw, GraphResourceUse::UNDEFINED, GraphResourceUse::UNDEFINED, color, GraphQueue::GRAPHICS),
        barrier(GraphBarrierKind::TRANSITION, aoRaw, GraphResourceUse::UNDEFINED, GraphResourceUse::UNORDERED_ACCESS, color, compute),
        barrier(GraphBarrierKind::QUEUE_BEGIN, RenderGraphBarrier::NO_RESOURCE, GraphResourceUse::EXTERNAL, GraphResourceUse::EXTERNAL, color, compute)};
    const std::vector<RenderGraphBarrier> aoBarriers = BarriersOf(report, 2);
    // 引き継ぎの資源の並び (Ao と AoRaw の順) は資源の添字の順なので、比べる前に揃える。
    ASSERT_EQ(aoBarriers.size(), handOff.size());
    for (const RenderGraphBarrier& expected : handOff) {
        EXPECT_NE(std::find(aoBarriers.begin(), aoBarriers.end(), expected), aoBarriers.end())
            << "kind=" << static_cast<int>(expected.kind) << " resource=" << expected.resource;
    }
    EXPECT_EQ(aoBarriers.back().kind, GraphBarrierKind::QUEUE_BEGIN);

    // 深度のコピーは区間と重なって GBuffer の深度を読む。読み取りのまま切り替えない (区間が読んでいる最中に状態を変えない)。
    EXPECT_TRUE(BarriersOfPlane(BarriersOf(report, 3), gbuffer, depth).empty());
    // ライティング: 待ってから、AO を描画キューの読み取りへ切り替える。
    const std::vector<RenderGraphBarrier> lighting = BarriersOf(report, 4);
    ASSERT_FALSE(lighting.empty());
    EXPECT_EQ(lighting.front().kind, GraphBarrierKind::QUEUE_WAIT);
    const auto aoRead = BarriersOfPlane(lighting, ao, color);
    ASSERT_EQ(aoRead.size(), 1u);
    EXPECT_EQ(aoRead[0], barrier(GraphBarrierKind::TRANSITION, ao, GraphResourceUse::UNORDERED_ACCESS, GraphResourceUse::SHADER_READ,
        color, GraphQueue::GRAPHICS));
}

/// @brief 描画先へ書くパスは、非同期コンピュートを望んでも描画キューで走る (コンピュートキューは描画先を扱えない)。
TEST_F(RenderGraphBarrierTest, RenderTargetWritersStayOnTheGraphicsQueue)
{
    using U = RenderResourceUsage;
    using Accesses = std::vector<renderer::RenderResourceAccess>;
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("HDR", TransientTarget());
    declaration.DeclareResource("Output", ImportedTarget());
    declaration.AddPass("Geometry", Accesses{{"HDR", U::Write}}, [] {}, true, GraphQueue::ASYNC_COMPUTE);
    declaration.AddPass("Composite", Accesses{{"HDR", U::Read}, {"Output", U::Write}}, [] {});
    declaration.SetOutputs({"Output"});

    const RenderGraphExecutionReport report = PlanWithAsyncCompute(declaration, true);
    EXPECT_EQ(report.passQueues.at(0), GraphQueue::GRAPHICS);
    EXPECT_TRUE(report.queueRuns.empty());
}

/// @brief 計画の文字列は、描画キュー以外で走るパスにキューを添え、受け渡しを Q>・Q<・W で示す。
TEST_F(RenderGraphBarrierTest, DescriptionShowsQueuesAndHandOffs)
{
    const std::string text = DescribeWithAsyncCompute(AsyncAoGraph(GraphQueue::ASYNC_COMPUTE), true);
    EXPECT_NE(text.find("pass 1 AO queue=ASYNC_COMPUTE\n"), std::string::npos) << text;
    EXPECT_NE(text.find(" Q>:ASYNC_COMPUTE"), std::string::npos) << text;
    EXPECT_NE(text.find("barriers 2 Q<:ASYNC_COMPUTE"), std::string::npos) << text;
    EXPECT_NE(text.find("barriers 4 W:ASYNC_COMPUTE"), std::string::npos) << text;
    EXPECT_EQ(text.find("pass 0 GBuffer queue="), std::string::npos) << "描画キューのパスにキューを添えた";
}

} // namespace fbzz::tests
