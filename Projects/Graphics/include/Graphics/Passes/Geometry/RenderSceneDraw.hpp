/// @file    RenderSceneDraw.hpp
/// @brief   抽出済みメッシュから描画定数を構築する共通入口。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Resources/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Renderer/Geometry/RenderGeometryInput.hpp>

namespace fbzz::renderer {
/// @note objectParams.z/w は頂点シェーダーが参照する GPU ボーンパレットの有無と行オフセット。
[[nodiscard]] inline PerObjectCB ObjectConstants(const RenderObject& object)
{
    PerObjectCB data{};
    data.world = object.world;
    data.worldInvTranspose = object.worldInvTranspose;
    data.objectParams.x = object.lodDither;
    data.objectParams.z = object.gpuBones.current.IsValid() ? 1.0f : 0.0f;
    data.objectParams.w = static_cast<float>(object.gpuBones.currentOffset);
    return data;
}

}
