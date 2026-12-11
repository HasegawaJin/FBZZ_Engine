/// @file    DecalDebugPass.cpp
/// @brief   DecalComponent の投影 OBB と投影方向 (-Y) を描く。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "DebugPasses.hpp"
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

namespace fbzz::scene {

std::string_view DecalDebugPass::Name() const
{
    return "DebugDecalBounds";
}

bool DecalDebugPass::IsEnabled(const Inputs& in) const
{
    return in.view.debugView.showDecalBounds;
}

void DecalDebugPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    constexpr math::Vector4 kBoxColor   = { 1.0f, 0.5f, 0.0f, 1.0f };
    constexpr math::Vector4 kArrowColor = { 1.0f, 0.8f, 0.0f, 1.0f };

    in.BeginLines();
    for (auto& go : in.view.scene.GameObjects()) {
        if (!go.activeInHierarchy()) {
            continue;
        }
        if (!fbzz::Layer::Contains(in.core.CullingMask(), go.layer)) {
            continue;
        }
        const auto* dc = go.GetComponent<DecalComponent>();
        if (!dc || !dc->enabled) {
            continue;
        }

        // DecalPass は GetWorldMatrix の単位立方体で投影する。ここもワールド TRS だけで組む
        //       (ローカル値を混ぜると親の下に置いたデカールで箱だけずれる)。
        const Transform& tf = go.transform;
        const math::Vector3 halfExtents = tf.worldScale * 0.5f;
        in.Draw().Box(tf.worldPosition, halfExtents, tf.worldRotation, kBoxColor);

        const math::Vector3 tip =
            tf.worldPosition - tf.worldRotation * math::Vector3{ 0.0f, halfExtents.y, 0.0f };
        in.Draw().Arrow(tf.worldPosition, tip,
                                   halfExtents.y * 0.2f, halfExtents.y * 0.06f, kArrowColor);
    }
    in.Draw().Flush();
}

} // namespace fbzz::scene
