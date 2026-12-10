/// @file    RayLightExtraction.cpp
/// @brief   RayTracing 拡張が、ラスタの上限に依存しない RT 用光源をシーンから集める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RayTracingExtraction.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Frame/View/Lighting/ColorTemperature.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <algorithm>
#include <limits>

namespace fbzz::scene::ray_tracing_extraction_detail {

namespace {

/// @param[in] owner 光源を所有する GameObject。
/// @return 所有者のレイヤーを 1 ビットで表したマスク。範囲外のレイヤーは 0。
uint32_t LayerMaskOf(const GameObject& owner)
{
    constexpr int LAYER_MASK_BITS = std::numeric_limits<uint32_t>::digits;
    const bool validLayer = owner.layer >= 0 && owner.layer < LAYER_MASK_BITS;
    return validLayer ? uint32_t{1} << owner.layer : 0u;
}

renderer::RayLightInput MakeRayLight(const Scene& scene, EntityID id, const GameObject& owner,
    const LightComponent& component, const math::Vector3& color, bool shadowsEnabled)
{
    const Transform& transform = owner.transform;
    renderer::RayLightInput light;
    light.objectId = {scene.GetRenderSceneGeneration(), id.index, id.generation};
    light.layerMask = LayerMaskOf(owner);
    light.type = static_cast<renderer::RayLightType>(component.type);
    light.position = transform.worldPosition;
    light.direction = transform.forward;
    light.tangent = transform.right;
    light.bitangent = transform.up;
    light.color = color;
    light.intensity = component.intensity;
    light.range = component.range;
    light.innerCone = component.innerCone;
    light.outerCone = component.outerCone;
    light.areaWidth = component.areaWidth;
    light.areaHeight = component.areaHeight;
    light.sourceRadius = component.sourceRadius;
    light.sourceLength = component.sourceLength;
    light.twoSided = component.areaTwoSided;
    light.castShadows = shadowsEnabled && component.castShadows;
    light.shadowStrength = component.shadowStrength;
    if (!component.cookiePath.empty()) {
        light.unsupportedFlags |= renderer::RAY_LIGHT_UNSUPPORTED_COOKIE;
    }
    if (light.layerMask == 0) {
        light.unsupportedFlags |= renderer::RAY_LIGHT_INVALID_LAYER;
    }
    return light;
}

} // namespace

void ExtractRayLights(const ExtractionExtensionContext& context, renderer::RayLightingPayload& output)
{
    Scene& scene = context.scene;
    const bool shadowsEnabled = context.settings->shadow.enabled;
    output.complete = true;

    // レイ用の入力はラスタの個数上限や影アトラスの空きに関係なく集める。
    // 所有オブジェクトの親階層まで有効かを確認し、シーンの並び順で並べる。
    for (EntityID id : scene.GetEntities<LightComponent>()) {
        const GameObject* owner = scene.GetGameObject(id);
        const LightComponent* component = scene.GetComponent<LightComponent>(id);
        if (!owner || !component || !owner->activeInHierarchy() || !component->enabled) {
            continue;
        }
        const math::Vector3 color = component->useColorTemperature
            ? renderer::ColorFromTemperature(component->colorTemperature) : component->color;
        output.lights.push_back(MakeRayLight(scene, id, *owner, *component, color, shadowsEnabled));
    }

    // 粒子光源の未対応は Raster の 256 本上限や GPU runtime の準備状態で消さない。
    for (EntityID id : scene.GetEntities<ParticleEmitter>()) {
        const GameObject* ownerObject = scene.GetGameObject(id);
        const ParticleEmitter* emitter = scene.GetComponent<ParticleEmitter>(id);
        if (!ownerObject || !emitter || !ownerObject->activeInHierarchy() || !emitter->settings.enabled
            || !emitter->settings.light.lightEnabled) {
            continue;
        }
        renderer::RayLightInput ray;
        ray.objectId = {scene.GetRenderSceneGeneration(), id.index, id.generation};
        ray.layerMask = LayerMaskOf(*ownerObject);
        ray.position = ownerObject->transform.worldPosition;
        ray.unsupportedFlags = renderer::RAY_LIGHT_UNSUPPORTED_PARTICLE;
        if (ray.layerMask == 0) {
            ray.unsupportedFlags |= renderer::RAY_LIGHT_INVALID_LAYER;
        }
        output.lights.push_back(ray);
    }

    // independent RayLightTable は初期段で昼夜カーブを解決しない。primary owner を診断に残す。
    // 昼夜を持つ空は、ラスタの昼夜カーブが有効な最初の SkyRenderer だけを見る。
    for (EntityID id : scene.GetEntities<SkyRenderer>()) {
        GameObject* ownerObject = scene.GetGameObject(id);
        const auto* skyComponent = scene.GetComponent<SkyRenderer>(id);
        if (!ownerObject || !skyComponent || !ownerObject->activeInHierarchy() || !skyComponent->enabled) {
            continue;
        }
        if (!skyComponent->dayNightEnabled) {
            break;
        }
        const auto primary = std::find_if(output.lights.rbegin(), output.lights.rend(),
            [](const renderer::RayLightInput& light) { return light.type == renderer::RayLightType::DIRECTIONAL; });
        if (primary != output.lights.rend()) {
            primary->unsupportedFlags |= renderer::RAY_LIGHT_UNSUPPORTED_DAY_NIGHT;
            break;
        }
        renderer::RayLightInput ray;
        ray.objectId = {scene.GetRenderSceneGeneration(), id.index, id.generation};
        ray.layerMask = LayerMaskOf(*ownerObject);
        ray.type = renderer::RayLightType::DIRECTIONAL;
        ray.unsupportedFlags = renderer::RAY_LIGHT_UNSUPPORTED_DAY_NIGHT;
        if (ray.layerMask == 0) {
            ray.unsupportedFlags |= renderer::RAY_LIGHT_INVALID_LAYER;
        }
        output.lights.push_back(ray);
        break;
    }
}

} // namespace fbzz::scene::ray_tracing_extraction_detail
