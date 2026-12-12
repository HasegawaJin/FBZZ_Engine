/// @file    RenderGraphBarrierTests.cpp
/// @brief   計画 (RenderGraphPlanner) がパスごとに作るバリアの並びを、申告から GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
/// @note 並びの中身 (種類・資源・前後の使い方)、読み → 読みの省略、領域の引き継ぎの順序、加速構造の同期の数、グラフの最後の受け渡しを固定する。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {

using renderer::GraphBarrierKind;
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

/// @return 種類 kind のバリアの数。
size_t CountKind(const std::vector<RenderGraphBarrier>& barriers, GraphBarrierKind kind)
{
    return static_cast<size_t>(std::count_if(barriers.begin(), barriers.end(),
        [kind](const RenderGraphBarrier& barrier) { return barrier.kind == kind; }));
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

    // Geometry: ヒープの領域を引き継ぎ、UNDEFINED から描画先へ切り替えて中身を捨てる。
    const std::vector<RenderGraphBarrier> geometry{
        {GraphBarrierKind::ALIASING, hdr, GraphResourceUse::UNDEFINED, GraphResourceUse::UNDEFINED},
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::UNDEFINED, GraphResourceUse::RENDER_TARGET},
        {GraphBarrierKind::DISCARD, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::RENDER_TARGET}};
    EXPECT_EQ(BarriersOf(report, 0), geometry);
    // Bloom: HDR を読み取りへ、Bloom は領域を引き継いで UAV へ。テクスチャ (UAV) の最初の使用は Discard しない。
    const std::vector<RenderGraphBarrier> bloomPass{
        {GraphBarrierKind::TRANSITION, hdr, GraphResourceUse::RENDER_TARGET, GraphResourceUse::SHADER_READ},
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
    // 3 つのパスが読むが、読み取りへの切り替えは最初の 1 回だけ。
    EXPECT_EQ(hdrToRead, 1u);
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
    EXPECT_NE(text.find("barriers 0 A:HDR T:HDR:UNDEFINED>RENDER_TARGET D:HDR\n"), std::string::npos) << text;
    EXPECT_NE(text.find("barriers 1 T:HDR:RENDER_TARGET>SHADER_READ T:Output:EXTERNAL>RENDER_TARGET\n"), std::string::npos) << text;
    EXPECT_NE(text.find("exit T:Output:RENDER_TARGET>EXTERNAL\n"), std::string::npos) << text;
}

} // namespace fbzz::tests
