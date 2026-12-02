/// @file    RenderProbeInput.hpp
/// @brief   プローブ描画の値入力と結果。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Resources/RenderConstants.hpp>
#include <span>
namespace fbzz::renderer {
class Camera;
inline constexpr size_t kLightProbeProjectCBSize = 448;
inline constexpr size_t kLightProbeDilateCBSize = 16;
struct RenderPassContext;
struct RenderReflectionProbeInput {
    math::Vector3 position;
    uint32_t sourceIndex = 0, sourceGeneration = 0;
    bool captureScene = false;
    ResourceHandle<RenderTargetTag> target;
    uint32_t resolution = 128;
    AtmosphereCB atmosphere;
};
struct RenderReflectionProbeResult {
    ResourceHandle<TextureTag> irradiance, prefilter;
    uint32_t prefilterMipCount = 0;
    bool immutablePublished = false;
};
/// @note DynamicScene は現在の直射光と world-space cloud shadow を捕捉し、主カメラ依存の shadow/cookie/AO は unavailable とする。
/// @note 捕捉専用 b4/b12 が無効なら false。主ビューの shadow 定数は変更しない。
FBZZ_GRAPHICS_API bool CaptureReflectionProbe(RenderPassContext&, const RenderReflectionProbeInput&, RenderReflectionProbeResult&);
/// @brief 指定カメラの前方を通常 Z の 2D HDR ターゲットへ描く。主ビューの可視性は使わない。
/// @param[in,out] context 現在のシーンと GPU 命令の記録先。
/// @param[in] input 描画先、所有者、縦の解像度と大気定数。ターゲットは呼出側が所有する。
/// @param[in] camera ワールド空間の撮影位置・姿勢、画角（度）、クリップ距離（m）。
/// @param[in] excludedIndices このシーンの撮影から除く実体のインデックス。昇順。
/// @return 必須の描画資源が無い場合は false。
FBZZ_GRAPHICS_API bool CaptureSurfaceView(RenderPassContext& context, const RenderReflectionProbeInput& input,
    const Camera& camera, std::span<const uint32_t> excludedIndices);
struct RenderLightProbeInput {
    uint32_t sourceIndex = 0, sourceGeneration = 0;
    math::Vector3 boxMin, boxSize;
    std::array<int, 3> runtimeGrid{};
    std::array<ResourceHandle<RenderTargetTag>, 6> runtimeFaces{}, runtimeFacing{};
    ResourceHandle<TextureTag> runtimeRawVolume, runtimeVolume, runtimeVisibility;
    int runtimeFaceSize = 0;
    bool rejectInsideGeometry = false;
    float deringing = 0;
};
FBZZ_GRAPHICS_API void BakeLightProbe(RenderPassContext&, const RenderLightProbeInput&, int, ResourceHandle<TextureTag>);
FBZZ_GRAPHICS_API void DilateLightProbeVolume(RenderPassContext&, const RenderLightProbeInput&);
}
