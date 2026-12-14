/// @file    ViewGpuProfiling.hpp
/// @brief   ビューの GPU 計測の準備と、計測結果をパスの撮影へ公開する入口。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/IGpuProfiler.hpp>

#include <cstdint>

namespace fbzz::renderer {

class RenderPassCapture;
struct RenderViewInputs;

/// @brief ビューの GPU 計測を準備し、後でパスの実行結果と照合する識別情報を返す。
/// @param[in,out] context 当該ビューの文脈。パスの計測区間のフック (gpuScopes) を profiler へつなぐ。
/// @param[in,out] profiler デバイスの計測窓口。パスの文脈は持たないので組み立て側が渡す。context と view の寿命の間、生きること。
/// @param[in,out] view 計測のフックを設定するビューの描画状態。
/// @param[in] viewKey ビューの識別子。数フレーム遅れて届く計測値を、正しいビューへ結び付けるために使う。
/// @param[in] sceneGeneration シーンの世代。
[[nodiscard]] FBZZ_GRAPHICS_API GpuProfilerViewMetadata PrepareViewGpuProfiling(RenderViewInputs& context,
    IGpuProfiler& profiler, RenderViewResources& view, uint32_t viewKey, uint64_t sceneGeneration);

/// @brief 描画結果と同じビューの CPU・GPU 計測をキャプチャへ公開する。
/// @param[in] profiler GPU 計測の最新結果を読むデバイスの計測窓口。
/// @param[in] view 直近に実行したビューの描画状態。
/// @param[in,out] capture 公開先。撮影しないなら nullptr で、何もしない。
FBZZ_GRAPHICS_API void FinishViewPassCapture(const IGpuProfiler& profiler, const RenderViewResources& view,
    RenderPassCapture* capture);

} // namespace fbzz::renderer
