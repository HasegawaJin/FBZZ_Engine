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
    for (size_t index = 0; index < report.executionOrder.size(); ++index) {
        out += "pass ";
        out += std::to_string(index);
        out += ' ';
        out += passName(report.executionOrder[index]);
        out += '\n';
    }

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
