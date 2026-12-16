/// @file    RenderDebugSnapshot.hpp
/// @brief   最後に描いたビューの診断値 (パスの所要時間・描画統計・実行計画)。
/// @author  Hasegawa Jin
/// @date    2026-05-28
/// @note 書き手は PublishRenderDebugView。読み手は Editor の Stats・Analysis・MCP。どちらもメインスレッドで動く。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderFrameStats.hpp>
#include <Graphics/RHI/Diagnostics/GpuProfiler.hpp>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 診断表示の描画統計。パスが数えた統計に、公開時に分かる値を足したもの。
struct RenderDebugStats : RenderFrameStats {
    uint32_t staticShadowUpdateMask = 0;  ///< 静的シャドウを更新したタイルのビットマスク。
    uint32_t staticShadowReadyMask = 0;  ///< 静的シャドウが使用可能なタイルのビットマスク。
    bool frustumCullingEnabled = false;  ///< 視錐台カリングが有効か。
    bool occlusionCullingEnabled = false;  ///< オクルージョンカリングが有効か。
    /// @note 視錐台を CPU で判定すると候補集めに含まれ、GPU で判定するとコンピュートに含まれる。同じパスの CPU と GPU の時間を並べて比べる。
    double meshCullCpuMs = -1.0;  ///< メッシュ判定パス (CullOccludedMeshes) の CPU 時間 [ms]。パスが動かなかったフレームは負。
};

/// @brief 1 ビューの描画が終わった時点の診断値の写し。
struct RenderDebugSnapshot {
    /// @note RenderGraphExecutionReport::profiles から詰めた {パス名, CPU時間(ms)} リスト。
    std::vector<std::pair<std::string, double>> passTimings;

    /// @note 同じビュー・構成の完了済み非同期 sample。現在画像の計測値ではない。
    std::vector<std::pair<std::string, double>> gpuPassTimings;

    uint32_t width  = 0;  ///< 描画先の幅 [px]。
    uint32_t height = 0;  ///< 描画先の高さ [px]。
    RenderDebugStats renderStats;  ///< 描画統計。

    /// @note RenderGraph::DescribeLastPlan() の結果。実行順・カリング・エイリアス割り当てを
    /// @note 1 行 1 項目で並べたテキストで、計測値は含まない。
    /// @note 実行順が変わったことは絵を見ても分からず «差分が取れること» が唯一の価値なので、
    /// @note       毎フレーム動く数値は混ぜない。パス構成が変わったフレームだけ更新されるため、
    /// @note       そのままでは前回の内容が残る。
    std::string planDescription;
    GpuProfilerViewMetadata gpuCurrentView;  ///< GPU 計測の対象になっているビュー。
    GpuProfilerSnapshot gpuProfiler;  ///< GPU プロファイラーのスナップショット。
};

/// @brief 最後に保存された診断値を返す。まだ無ければ既定値。
[[nodiscard]] FBZZ_GRAPHICS_API const RenderDebugSnapshot& LastRenderDebugSnapshot();

/// @brief 診断値を保存する。値を控えるだけで、ImGui にも GPU にも触れない。
/// @param[in] snapshot 保存する値。
FBZZ_GRAPHICS_API void StoreRenderDebugSnapshot(RenderDebugSnapshot snapshot);

} // namespace fbzz::renderer
