/// @file    RenderGraphDescribe.cpp
/// @brief   レンダーグラフの計画と実行結果を、人が読めるテキスト (パス・資源・形式・種別) にして説明する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @brief 資源の使い方の表示名。
const char* DescribeUse(GraphResourceUse use)
{
    switch (use) {
    case GraphResourceUse::UNDEFINED:
        return "UNDEFINED";
    case GraphResourceUse::EXTERNAL:
        return "EXTERNAL";
    case GraphResourceUse::RENDER_TARGET:
        return "RENDER_TARGET";
    case GraphResourceUse::SHADER_READ:
        return "SHADER_READ";
    case GraphResourceUse::UNORDERED_ACCESS:
        return "UNORDERED_ACCESS";
    }
    return "?";
}

/// @brief キューの表示名。
const char* DescribeQueue(GraphQueue queue)
{
    switch (queue) {
    case GraphQueue::GRAPHICS:
        return "GRAPHICS";
    case GraphQueue::ASYNC_COMPUTE:
        return "ASYNC_COMPUTE";
    }
    return "?";
}

/// @brief バリアが指す資源の面の名前を足す。色の面 (とテクスチャ) は資源名だけ、深度の面は資源名に ".depth" を付ける。
void AppendPlaneName(std::string& out, const RenderGraphBarrier& barrier, const std::vector<RenderGraphResourceLifetime>& lifetimes)
{
    if (barrier.resource >= lifetimes.size()) {
        return;
    }
    out += lifetimes[barrier.resource].name;
    if (barrier.plane == GraphResourcePlane::DEPTH) {
        out += ".depth";
    }
}

/// @brief バリア 1 本を短い字句にして足す。T:面:前>後 (切り替え)、A:面 (領域の引き継ぎ)、D:面 (初期化)、S (加速構造の同期)。面は «資源名» か «資源名.depth»。
/// @note キューの受け渡しは Q>:キュー (区間の開始)、Q<:キュー (区間の終わり)、W:キュー (描画キューが区間の完了を待つ)。
void AppendBarrier(std::string& out, const RenderGraphBarrier& barrier, const std::vector<RenderGraphResourceLifetime>& lifetimes)
{
    out += ' ';
    switch (barrier.kind) {
    case GraphBarrierKind::TRANSITION:
        out += "T:";
        AppendPlaneName(out, barrier, lifetimes);
        out += ':';
        out += DescribeUse(barrier.before);
        out += '>';
        out += DescribeUse(barrier.after);
        return;
    case GraphBarrierKind::ALIASING:
        out += "A:";
        AppendPlaneName(out, barrier, lifetimes);
        return;
    case GraphBarrierKind::DISCARD:
        out += "D:";
        AppendPlaneName(out, barrier, lifetimes);
        return;
    case GraphBarrierKind::AS_SYNC:
        out += 'S';
        return;
    case GraphBarrierKind::QUEUE_BEGIN:
        out += "Q>:";
        out += DescribeQueue(barrier.queue);
        return;
    case GraphBarrierKind::QUEUE_END:
        out += "Q<:";
        out += DescribeQueue(barrier.queue);
        return;
    case GraphBarrierKind::QUEUE_WAIT:
        out += "W:";
        out += DescribeQueue(barrier.queue);
        return;
    }
}

/// @brief パスごとのバリアの並び (実行順の位置で示す) と、最後に出すバリアを 1 行ずつ足す。
void AppendBarrierLines(std::string& out, const RenderGraphExecutionReport& report)
{
    for (size_t position = 0; position < report.executionOrder.size(); ++position) {
        const size_t passIndex = report.executionOrder[position];
        if (passIndex >= report.passBarriers.size() || report.passBarriers[passIndex].empty()) {
            continue;
        }
        out += "barriers ";
        out += std::to_string(position);
        for (const RenderGraphBarrier& barrier : report.passBarriers[passIndex]) {
            AppendBarrier(out, barrier, report.lifetimes);
        }
        out += '\n';
    }
    if (report.exitBarriers.empty()) {
        return;
    }
    out += "exit";
    for (const RenderGraphBarrier& barrier : report.exitBarriers) {
        AppendBarrier(out, barrier, report.lifetimes);
    }
    out += '\n';
}

/// @brief 実行順を 1 パス 1 行で足す。描画キュー以外で走るパスだけ、キューを添える (すべて描画キューなら以前と同じ行になる)。
void AppendPassLines(std::string& out, const RenderGraphDeclaration& declaration, const RenderGraphExecutionReport& report)
{
    const auto& passes = declaration.Passes();
    for (size_t index = 0; index < report.executionOrder.size(); ++index) {
        const size_t passIndex = report.executionOrder[index];
        out += "pass ";
        out += std::to_string(index);
        out += ' ';
        out += passIndex < passes.size() ? passes[passIndex].name : std::string("<invalid>");
        if (passIndex < report.passQueues.size() && report.passQueues[passIndex] != GraphQueue::GRAPHICS) {
            out += " queue=";
            out += DescribeQueue(report.passQueues[passIndex]);
        }
        out += '\n';
    }
}

} // namespace

std::string RenderGraphPlanner::Describe(const RenderGraphDeclaration& declaration,
                                         const RenderGraphExecutionReport& report) const
{
    // 計画を人が読める文字列にする。デバッグ表示やテストでの比較用で、実行順・外したパス・リソースの寿命を 1 行ずつ並べる。

    // パス番号から名前を引く小さな関数。範囲外の番号でも落ちないよう "<invalid>" を返す。
    const auto passName = [&declaration](size_t passIndex) -> std::string {
        const auto& passes = declaration.Passes();
        return passIndex < passes.size() ? passes[passIndex].name : std::string("<invalid>");
    };

    // 先頭行: 並べ方の方針 (登録順 / リソース寿命の最小化)。
    std::string out = "policy ";
    out += (m_mode == RenderGraphScheduleMode::MinimizeLifetimes) ? "MinimizeLifetimes"
                                                                  : "RegistrationOrder";
    out += '\n';

    // '+' で繋がず += を並べるのは、const char* / std::string / char が混ざる長い連鎖だと
    // オーバーロード解決の候補が組み合わせで膨らむため。実際に MSVC が「'+' を std::string
    // に適用できない」と落ちた。+= の並びなら 1 手ずつ解決され足す順序もそのまま見える。
    // 実行順を 1 パス 1 行で出す。
    AppendPassLines(out, declaration, report);

    // 最終出力に関係ないため実行から外されたパス。
    for (const size_t passIndex : report.culledPasses) {
        out += "culled ";
        out += passName(passIndex);
        out += '\n';
    }

    // ヒープごとの大きさ (ピークのメモリ)・同時に生きている量の下限・置いた資源の数。
    uint64_t totalHeapBytes = 0;
    for (size_t index = 0; index < report.heaps.size(); ++index) {
        const RenderGraphHeapLayout& heap = report.heaps[index];
        out += "heap ";
        out += std::to_string(index);
        out += " class=";
        out += std::to_string(heap.heapClass);
        out += heap.shared ? " shared" : " private";
        out += " size=";
        out += std::to_string(heap.sizeBytes);
        out += " liveMin=";
        out += std::to_string(heap.liveLowerBoundBytes);
        out += " count=";
        out += std::to_string(heap.resourceCount);
        out += '\n';
        totalHeapBytes += heap.sizeBytes;
    }
    out += "peak=";
    out += std::to_string(totalHeapBytes);
    out += '\n';

    // リソースごとの寿命 (最初と最後に使うパスの実行順位置)、ヒープ上の置き場所、種類・大きさ・形式・各種フラグ。
    for (const auto& lifetime : report.lifetimes) {
        out += "res ";
        out += lifetime.name;
        out += " first=";
        out += std::to_string(lifetime.firstPass);
        out += " last=";
        out += std::to_string(lifetime.lastPass);
        if (lifetime.heapIndex >= 0) {
            // ヒープに置く資源は、置いたヒープの番号・先頭からの位置・置く大きさを出す。領域を共有するなら shared も付ける。
            out += " heap=";
            out += std::to_string(lifetime.heapIndex);
            out += " offset=";
            out += std::to_string(lifetime.heapOffset);
            out += " placed=";
            out += std::to_string(lifetime.placedBytes);
            if (lifetime.sharesMemory) {
                out += " shared";
            }
        }
        out += " kind=";
        out += DescribeKind(lifetime.desc.kind);
        out += " size=";
        out += std::to_string(lifetime.desc.width);
        out += 'x';
        out += std::to_string(lifetime.desc.height);
        out += " fmt=";
        out += DescribeFormat(lifetime.desc.format);
        out += " colors=";
        out += std::to_string(lifetime.desc.colorCount);
        if (lifetime.desc.withDepth) {
            out += " depth";
        }
        if (lifetime.desc.external) {
            out += " external";
        }
        if (lifetime.desc.transient) {
            out += " transient";
        }
        if (lifetime.desc.byteSize != 0) {
            out += " bytes=";
            out += std::to_string(lifetime.desc.byteSize);
        }
        if (lifetime.desc.stride != 0) {
            out += " stride=";
            out += std::to_string(lifetime.desc.stride);
        }
        if (!lifetime.desc.allowAliasing) {
            out += " noalias";
        }
        out += '\n';
    }

    // パスの直前に出すバリアの並び。申告を直して切り替えが増減したことを差分で確かめられる。
    AppendBarrierLines(out, report);
    return out;
}

const char* RenderGraphPlanner::DescribeFormat(Format format)
{
    // ピクセル形式を表示用の名前に変える。Describe の出力で使う。
    switch (format) {
    case Format::RGBA16F:
        return "RGBA16F";
    case Format::RGBA8:
        return "RGBA8";
    case Format::R11G11B10F:
        return "R11G11B10F";
    case Format::RG16F:
        return "RG16F";
    case Format::R16F:
        return "R16F";
    case Format::R8:
        return "R8";
    }
    return "?";
}

const char* RenderGraphPlanner::DescribeKind(RenderGraphResourceKind kind)
{
    // リソースの種類を表示用の名前に変える。Describe の出力で使う。
    switch (kind) {
    case RenderGraphResourceKind::RenderTarget:
        return "RenderTarget";
    case RenderGraphResourceKind::Texture:
        return "Texture";
    case RenderGraphResourceKind::Buffer:
        return "Buffer";
    case RenderGraphResourceKind::AccelerationStructure:
        return "AccelerationStructure";
    case RenderGraphResourceKind::Unknown:
        break;
    }
    return "Unknown";
}

} // namespace fbzz::renderer
