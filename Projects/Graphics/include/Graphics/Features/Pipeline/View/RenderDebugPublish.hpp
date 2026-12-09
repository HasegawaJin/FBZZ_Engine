/// @file    RenderDebugPublish.hpp
/// @brief   ビューのパス計測と描画統計をデバッグ表示 (RenderDebugOverlay) へ公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note RHI の表示部が Features の描画状態を知らないよう、公開側をこのヘッダーへ分けている。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/IGpuProfiler.hpp>

namespace fbzz::renderer {

struct RenderPassOutputs;
struct RenderViewInputs;
struct RenderViewResources;

/// @brief ビューのパス計測と描画統計をデバッグ表示へ公開する。
/// @param[in] context 設定を持つパスの文脈。
/// @param[in] out 描画統計・静的影キャッシュの結果を持つ、このビューの実行結果。
/// @param[in] profiler GPU 計測の最新結果を読むデバイスの計測窓口。パスの文脈は持たないので組み立て側が渡す。
/// @param[in] view 計測を読むビューの描画状態。
/// @param[in] graphExecuted このフレームでグラフを実行したか。false なら GPU 計測の現在ビューを空にする。
/// @note ハンドルを静的領域へ保存するだけで ImGui / GPU に触れない。GPU レンダリング中から安全に呼べる。
FBZZ_GRAPHICS_API void PublishRenderDebugView(const RenderViewInputs& context, const RenderPassOutputs& out, const IGpuProfiler& profiler,
    const RenderViewResources& view, bool graphExecuted);

} // namespace fbzz::renderer
