/// @file    RenderProbeInput.hpp
/// @brief   プローブ描画の値入力と結果。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <array>
namespace fbzz::renderer {
inline constexpr size_t kLightProbeProjectCBSize = 448;
inline constexpr size_t kLightProbeDilateCBSize = 16;
struct RenderReflectionProbeInput {
    math::Vector3 position;  ///< プローブの位置 (ワールド空間 [m])。
    uint32_t sourceIndex = 0, sourceGeneration = 0;  ///< 元オブジェクトの番号と世代。
    bool captureScene = false;  ///< シーンを描いてキャプチャするか。
    ResourceHandle<RenderTargetTag> target;  ///< キャプチャ先のキューブマップ。
    uint32_t resolution = 128;  ///< キューブマップの 1 面の解像度 [px]。
    AtmosphereCB atmosphere;  ///< キャプチャ時の大気パラメーター。
};
struct RenderReflectionProbeResult {
    ResourceHandle<TextureTag> irradiance, prefilter;  ///< 畳み込み済みの放射照度マップと、鏡面のプリフィルターマップ。
    uint32_t prefilterMipCount = 0;  ///< プリフィルターマップの mip 数。
    bool immutablePublished = false;  ///< 結果が不変の資源として公開済みか。
};
struct RenderLightProbeInput {
    uint32_t sourceIndex = 0, sourceGeneration = 0;  ///< 元オブジェクトの番号と世代。
    math::Vector3 boxMin, boxSize;  ///< ボリュームの AABB の最小点とサイズ (ワールド空間 [m])。
    std::array<int, 3> runtimeGrid{};  ///< ランタイムで焼くボリュームの格子数 (X, Y, Z)。
    std::array<ResourceHandle<RenderTargetTag>, 6> runtimeFaces{}, runtimeFacing{};  ///< ランタイムで描く 6 面のキューブ面と、その向きを記録する面。
    ResourceHandle<TextureTag> runtimeRawVolume, runtimeVolume, runtimeVisibility;  ///< ランタイムで焼く生のボリューム・出力ボリューム・可視性のテクスチャ。
    int runtimeFaceSize = 0;  ///< ランタイムで描くキューブ面の一辺 [px]。
    bool rejectInsideGeometry = false;  ///< ジオメトリ内部のサンプルを除外するか。
    float deringing = 0;  ///< リンギング (波打ち) を抑える強さ。0 で無効。
};
}
