/// @file    RenderProbeCapture.hpp
/// @brief   反射プローブの捕捉とライトプローブのベイクを GPU 命令へ記録する関数。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <span>

namespace fbzz::renderer {

class Camera;
struct RenderViewInputs;
struct AdvancedGraphicsCB;

/// @note 値入力と結果の型は Frame/RenderData/RenderProbeInput.hpp が持つ。ここは RenderViewInputs へ記録する実行側だけを宣言する。
/// @see Docs/design/graphics-library.md

/// @note DynamicScene は現在の直射光と world-space cloud shadow を捕捉し、主カメラ依存の shadow/cookie/AO は unavailable とする。
/// @note 捕捉専用 b4/b12 が無効なら false。主ビューの shadow 定数は変更しない。
FBZZ_GRAPHICS_API bool CaptureReflectionProbe(const RenderViewInputs&, const RenderReflectionProbeInput&, RenderReflectionProbeResult&);
/// @brief 指定カメラの前方を通常 Z の 2D HDR ターゲットへ描く。主ビューの可視性は使わない。
/// @param[in,out] context 現在のシーンと GPU 命令の記録先。
/// @param[in] input 描画先、所有者、縦の解像度と大気定数。ターゲットは呼出側が所有する。
/// @param[in] camera ワールド空間の撮影位置・姿勢、画角（度）、クリップ距離（m）。
/// @param[in] excludedIndices このシーンの撮影から除く実体のインデックス。昇順。
/// @return 必須の描画資源が無い場合は false。
FBZZ_GRAPHICS_API bool CaptureSurfaceView(const RenderViewInputs& context, const RenderReflectionProbeInput& input,
    const Camera& camera, std::span<const uint32_t> excludedIndices);
/// @brief 鏡などの面撮影で、材質が主ビューと同じ IBL・天候・Light Probe Volume で照らされるよう b8 を用意する。
/// @param[in,out] context 撮影するビューの文脈。成功時は surfaceCaptureAdvancedCB に撮影用の定数バッファを設定する。
///                        呼出側は撮影を終えたら surfaceCaptureAdvancedCB を空に戻す (キューブ撮影へ持ち越さない)。
/// @param[in] viewShading 主ビューがこのフレームに確定した b8。null なら何もせず、材質は IBL なしの環境光で照らされる。
/// @return 撮影用の b8 を設定した場合は true。共有の定数バッファが無いときも false。
/// @note 画面空間 AO と接触影は主カメラの画素に対応するため 0 にする。撮影時に IBL のキューブが揃っていなければ IBL も切る。
FBZZ_GRAPHICS_API bool PrepareSurfaceCaptureShading(RenderViewInputs& context, const AdvancedGraphicsCB* viewShading);

FBZZ_GRAPHICS_API void BakeLightProbe(const RenderViewInputs&, const RenderLightProbeInput&, int, ResourceHandle<TextureTag>);
FBZZ_GRAPHICS_API void DilateLightProbeVolume(const RenderViewInputs&, const RenderLightProbeInput&);

}
