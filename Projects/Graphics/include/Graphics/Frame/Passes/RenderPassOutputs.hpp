/// @file    RenderPassOutputs.hpp
/// @brief   パスが実行中に書き、呼び出し側 (組み立て・診断・テスト) が実行後に読む出力。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#pragma once
#include <Graphics/Frame/Passes/Context/RenderFrameStats.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace fbzz::renderer {

/// @brief スキニングの処理済み状態とバッチの記録結果。
/// @note RenderPassOutputs が束ねる基底型の 1 つ。メンバー名は RenderViewInputs 時代と同じ。
/// @see Docs/design/graphics-library.md
struct RenderSkinningOutput {
    bool skinningExecuted = false; ///< このビューの実行でスキニングパスを処理済みかどうか。
    /// @note 明示的に有効化したワーカーは値だけを返す。実行記録はネイティブポインターや生成側の入力を借用しない。
    RenderSkinningBatchReceipt skinningBatchReceipt; ///< 借用ネイティブ資源を持たない、スキニングバッチの記録結果。
};

/// @brief 平行光源の静的影キャッシュの、今回の実行で決まった結果。入力 (RenderShadowState::staticShadowCache) は変えない。
struct StaticShadowCacheResult {
    uint32_t cascadeMask = 0; ///< このフレームに静的キャッシュを使うカスケードのビット集合。入力の cascadeMask のうち、必要な資源がそろい使えると判定したもの。
    uint32_t readyMask = 0; ///< キャッシュから当該フレームへ公開できるカスケードのビット集合。
    uint32_t updateMask = 0; ///< このフレームに再描画したカスケードのビット集合。
    std::array<uint64_t, kMaxShadowCascades> contentKeys{}; ///< 次のフレームが照合するカスケード別のキャッシュ内容キー。
};

/// @brief 固定 Spot の静的影キャッシュの、今回の実行で決まった結果。入力 (RenderShadowState::staticPunctualShadowCache) は変えない。
struct StaticPunctualShadowCacheResult {
    uint32_t readyMask = 0; ///< 当該フレームに静的深度を復元する論理ビューのビット集合。
    uint32_t publishedTileMask = 0; ///< 次フレームも使える物理タイルのビット集合。実行されなかったフレームは 0。
    uint32_t updateMask = 0; ///< 当該フレームに静的深度を作り直した物理タイルのビット集合。
    std::array<uint64_t, kMaxPunctualShadows> contentKeys{}; ///< 次のフレームが照合する物理タイル順の射影・キャスター内容キー。
};

/// @brief 静的影キャッシュの結果。
/// @note RenderPassOutputs が束ねる基底型の 1 つ。
struct RenderShadowOutputs {
    StaticShadowCacheResult staticShadowCache; ///< 平行光源の静的影キャッシュの結果。
    StaticPunctualShadowCacheResult staticPunctualShadowCache; ///< 固定 Spot の静的影キャッシュの結果。
};

/// @brief GPU 遮蔽カリングへ渡す、実行中に作る行バッファ。
/// @note RenderPassOutputs が束ねる基底型の 1 つ。書き手は InstanceGpuCuller だけで、Execute 中の最初の要求で作り、同じビューの実行の間は使い回す。
/// @note 出力は 1 ビュー・1 フレームごとに作り直すので、前のフレームの値は残らない (以前は入力側の mutable な欄を、準備のたびに空へ戻していた)。
struct RenderOcclusionOutput {
    ResourceHandle<StructuredBufferTag> occlusionGpuRows; ///< GPU の遮蔽判定へアップロードした描画候補の行バッファ。まだ作っていなければ無効なハンドル。
};

/// @brief パスが実行中に書き、呼び出し側が実行後に読む結果。後段のパスは読まない (パス間の値はブラックボードへ)。
/// @note 描画統計 (統計は加算するだけで依存ではないので、ブラックボードにしない)・スキニングの受領票・静的影キャッシュの結果を束ねる。
/// @note 値でコピーできる。1 ビュー・1 フレームごとに作り、実行されなかったフレームは既定値 (0) のままになる。
/// @note 撮影用の別ビュー (反射プローブなど) は、撮影ごとに新しく作って捨てる。本体の統計には加算されない。
/// @see Docs/design/graphics-library.md
struct RenderPassOutputs :
    RenderSkinningOutput,
    RenderShadowOutputs,
    RenderOcclusionOutput {
    RenderFrameStats stats; ///< このビューの描画統計。加算するだけで、後段のパスは読まない。
};

/// @brief 実行の前に、静的影キャッシュの内容キーを入力 (前フレームの値) から出力へ写す。
/// @note パスは作り直したタイルのキーだけを上書きする。更新しないタイルが前のキーを保つには、この写しが要る。
inline void SeedStaticShadowKeys(const RenderViewInputs& in, RenderPassOutputs& out)
{
    out.staticShadowCache.contentKeys = in.staticShadowCache.contentKeys;
    out.staticPunctualShadowCache.contentKeys = in.staticPunctualShadowCache.contentKeys;
}

/// @brief DrawCall 1 件がインスタンス 1 つぶんで描く三角形数。
/// @note indexCount=0 の非インデックス描画 (フルスクリーン三角形・SV_VertexID 生成ジオメトリ) は
/// @note vertexCount を 3 で割る必要があり、加算側で毎回書き分けると数え間違いが起きる。
[[nodiscard]] inline uint32_t DrawCallTrianglesPerInstance(const renderer::DrawCall& call)
{
    switch (call.topology) {
    case renderer::PrimitiveTopology::TRIANGLE_LIST:
        return (call.indexCount > 0 ? call.indexCount : call.vertexCount) / 3u;
    case renderer::PrimitiveTopology::TRIANGLE_STRIP:
        return call.indexCount > 0 ? call.stripTriangleCount : (std::max)(call.vertexCount, 2u) - 2u;
    case renderer::PrimitiveTopology::LINE_LIST:
        break;
    }
    return 0;
}

/// @brief DrawCall 1 件がインスタンス 1 つぶんで描く頂点数。
/// @note インデックス描画では「メッシュのユニーク頂点数」を表示したいので vertexCount を
/// @note 優先し、埋めていないパスのために indexCount へフォールバックする。
[[nodiscard]] inline uint32_t DrawCallVerticesPerInstance(const renderer::DrawCall& call)
{
    return call.vertexCount > 0 ? call.vertexCount : call.indexCount;
}

/// @note DrawCall 1 件が描く三角形数 (インスタンシングを含む)。instanceCount が 0 なら 1 個として数える。
[[nodiscard]] inline int DrawCallTriangleCount(const renderer::DrawCall& call)
{
    return static_cast<int>(DrawCallTrianglesPerInstance(call) * (call.instanceCount > 0 ? call.instanceCount : 1u));
}

/// @note DrawCall 1 件が描く頂点数 (インスタンシングを含む)。instanceCount が 0 なら 1 個として数える。
[[nodiscard]] inline int DrawCallVertexCount(const renderer::DrawCall& call)
{
    return static_cast<int>(DrawCallVerticesPerInstance(call) * (call.instanceCount > 0 ? call.instanceCount : 1u));
}

/// @brief 送った描画 1 件ぶんの統計 (描画数・頂点数・三角形数) を加算する。送信はしない。
/// @param[in,out] out 統計の書き込み先。
/// @param[in] shadow 影の描画なら true。光源視点の描画数と三角形数だけを別に数え、カメラ統計に混ぜない。
/// @param[in] call 送った描画。三角形数・頂点数は call.instanceCount 倍で数える。
inline void AccumulateDrawStats(RenderPassOutputs& out, bool shadow, const renderer::DrawCall& call)
{
    if (shadow) {
        ++out.stats.shadowDrawCalls;
        out.stats.shadowTriangleCount += DrawCallTriangleCount(call);
        return;
    }
    ++out.stats.drawCalls;
    out.stats.vertexCount += DrawCallVertexCount(call);
    out.stats.triangleCount += DrawCallTriangleCount(call);
}

/// @brief インスタンス数を GPU が決める間接描画 1 件ぶんの統計を加算する。送信はしない。
/// @param[in,out] out 統計の書き込み先。
/// @param[in] shadow 影の描画なら true。
/// @param[in] call 送った間接描画。call.instanceCount は GPU が書く個数の上限 (配置の総数) なので、三角形数・頂点数には使わない。
/// @param[in] knownInstances CPU で同じ規則で数えた、この描画のインスタンス数。nullopt なら三角形数・頂点数へ足さない。
/// @note CPU は可視数を GPU から読み戻さない。見積もりの無いカメラ視点の描画は stats.gpuDeterminedDrawCalls で数え、三角形数が一部の描画を含まないことを示す。
/// @see Docs/design/instanced-mesh.md
inline void AccumulateGpuSizedDrawStats(RenderPassOutputs& out, bool shadow, const renderer::DrawCall& call,
    std::optional<uint32_t> knownInstances)
{
    // 見積もった個数があれば、その個数ぶんだけ数える。0 個なら描画数だけが増える。
    if (knownInstances) {
        const uint32_t triangles = DrawCallTrianglesPerInstance(call) * *knownInstances;
        if (shadow) {
            ++out.stats.shadowDrawCalls;
            out.stats.shadowTriangleCount += static_cast<int>(triangles);
            return;
        }
        ++out.stats.drawCalls;
        out.stats.vertexCount += static_cast<int>(DrawCallVerticesPerInstance(call) * *knownInstances);
        out.stats.triangleCount += static_cast<int>(triangles);
        return;
    }
    // 個数が分からない描画は、描画数だけを数える。
    if (shadow) {
        ++out.stats.shadowDrawCalls;
        return;
    }
    ++out.stats.drawCalls;
    ++out.stats.gpuDeterminedDrawCalls;
}

/// @note ジオメトリ系パス共通の Submit ラッパー。カメラ視点の描画統計を同時に加算する。
/// @note Stats パネルは「実際に GPU へ投げた描画」の数値でなければ意味がない。各パスが
/// @note このヘルパーを使うことで、パスを増やしても統計が自動的に追従する。
/// @param[in] core 描画の記録先と資源の管理器を引く共通の窓口 (ViewCore)。
/// @param[in,out] out 統計の書き込み先。
/// @param[in] call 提出する描画コール。
inline void SubmitCounted(const ViewCore& core, RenderPassOutputs& out, const renderer::DrawCall& call)
{
    core.Commands().Submit(call, core.Resources());
    AccumulateDrawStats(out, false, call);
}

/// @note シャドウマップ用 Submit ラッパー。光源視点の描画をカメラ統計と分けて集計する。
/// @param[in] core 描画の記録先と資源の管理器を引く共通の窓口 (ViewCore)。
/// @param[in,out] out 統計の書き込み先。
/// @param[in] call 提出する描画コール。
inline void SubmitCountedShadow(const ViewCore& core, RenderPassOutputs& out, const renderer::DrawCall& call)
{
    core.Commands().Submit(call, core.Resources());
    AccumulateDrawStats(out, true, call);
}

}
