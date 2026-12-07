/// @file    RenderProbeInput.hpp
/// @brief   プローブ描画の値入力と結果。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Pipeline/Resources/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <array>
namespace fbzz::renderer {
inline constexpr size_t kLightProbeProjectCBSize = 448;
inline constexpr size_t kLightProbeDilateCBSize = 16;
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
}
