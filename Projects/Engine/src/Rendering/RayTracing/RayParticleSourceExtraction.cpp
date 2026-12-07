/// @file    RayParticleSourceExtraction.cpp
/// @brief   RayTracing 拡張が、レイで描けない粒子の発生元を集める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RayTracingExtraction.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>

namespace fbzz::scene::ray_tracing_extraction_detail {

void ExtractRayParticleSources(const Scene& scene, renderer::RayEffectPayload& output)
{
    for (EntityID id : scene.GetEntities<ParticleEmitter>()) {
        auto* ownerObject = scene.GetGameObject(id);
        const auto* emitter = ownerObject ? ownerObject->GetComponent<ParticleEmitter>() : nullptr;
        if (!ownerObject || !ownerObject->activeInHierarchy() || !emitter || !emitter->settings.enabled) {
            continue;
        }
        const bool usesGpuSimulation = CanUseGpuSimulation(emitter->settings, &emitter->runtime.material);
        // CPU メッシュ粒子の除外と個数ゼロの扱いをラスタライズと揃える。カメラ、LOD、予算、可視粒子数は発生源の有無を示さない。
        if (usesGpuSimulation ? emitter->settings.maxParticles <= 0
                : !emitter->settings.meshParticlePath.empty() || emitter->runtime.particles.empty()) {
            continue;
        }
        const uint32_t layerMask = ownerObject->layer >= 0 && ownerObject->layer < 32 ? uint32_t{1} << ownerObject->layer : 0;
        output.unsupportedEffects.push_back({id.index, id.generation, layerMask,
            renderer::RenderRayUnsupportedEffect::PARTICLE});
    }
}

} // namespace fbzz::scene::ray_tracing_extraction_detail
