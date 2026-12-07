/// @file    RenderLightExtractor.cpp
/// @brief   シーンのライトを収集して描画用の光源設定を組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-09-21

#include "RenderLightExtraction.hpp"
#include <Graphics/Pipeline/Resources/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Renderer/View/Camera.hpp>
#include <Graphics/Renderer/View/Lighting/LightSystem.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Graphics/Renderer/View/Lighting/ColorTemperature.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace fbzz::scene {

namespace {

using namespace light_extraction_detail;

constexpr float LIGHT_HALF_SIZE = 0.5f;
constexpr float MIN_AREA_LIGHT_SIZE = 0.001f;
constexpr float MIN_LIGHT_PROJECTION_RANGE = 0.05f;
constexpr float MIN_LIGHT_PROJECTION_NEAR = 0.01f;

renderer::RayLightInput MakeRayLight(const Scene& scene, EntityID id, const GameObject& owner,
    const LightComponent& component, const math::Vector3& color, bool shadowsEnabled)
{
    const Transform& transform = owner.transform;
    renderer::RayLightInput light;
    light.objectId = {scene.GetRenderSceneGeneration(), id.index, id.generation};
    constexpr int LAYER_MASK_BITS = std::numeric_limits<uint32_t>::digits;
    const bool validLayer = owner.layer >= 0 && owner.layer < LAYER_MASK_BITS;
    light.layerMask = validLayer ? uint32_t{1} << owner.layer : 0u;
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
    if (!validLayer) {
        light.unsupportedFlags |= renderer::RAY_LIGHT_INVALID_LAYER;
    }
    return light;
}

void SetDirectionalLight(RenderLightExtraction& output, EntityID id, const Transform& transform,
    const LightComponent& component, const math::Vector3& color)
{
    output.lightData.lightDir = transform.forward.Normalized();
    output.lightData.lightColor = color;
    output.lightData.lightIntensity = component.intensity;
    output.dirCastShadows = component.castShadows;
    output.dirShadowBias = component.shadowBias;
    output.shadowStrength = component.shadowStrength;
    output.dirShadowDistance = component.shadowDistance;

    const bool hasShadow = component.castShadows && component.shadowStrength > 0.0f;
    output.dirShadowBakeLight = hasShadow && component.shadowMode == LightComponent::ShadowMode::AUTO_BAKE
        ? id : EntityID::INVALID;
    output.dirCachedFarShadowLight = hasShadow && component.shadowMode == LightComponent::ShadowMode::CACHED_FAR_CASCADE
        ? id : EntityID::INVALID;
}

renderer::PunctualLightGPU MakePunctualLight(const Transform& transform,
    const LightComponent& component, const math::Vector3& color)
{
    using LightType = renderer::PunctualLightType;

    // 親の移動と回転を反映するため、位置と各軸にはワールド座標を使う。
    renderer::PunctualLightGPU light{};
    light.position = transform.worldPosition;
    light.range = component.range;
    light.color = color;
    light.intensity = component.intensity;
    light.type = static_cast<uint32_t>(LightType::Point);
    light.direction = {0.0f, -1.0f, 0.0f};
    light.tangent = {1.0f, 0.0f, 0.0f};
    light.bitangent = {0.0f, 1.0f, 0.0f};
    // 点・スポットの半径はハイライトの広がりと影のにじみ幅に使う。
    light.halfWidth = (std::max)(component.sourceRadius, 0.0f);

    switch (component.type) {
    case LightComponent::Type::Spot:
        light.type = static_cast<uint32_t>(LightType::Spot);
        light.direction = transform.forward.Normalized();
        light.innerCos = std::cos(component.innerCone * DEGREES_TO_RADIANS);
        light.outerCos = std::cos(component.outerCone * DEGREES_TO_RADIANS);
        break;
    case LightComponent::Type::Sphere:
        light.type = static_cast<uint32_t>(LightType::Sphere);
        break;
    case LightComponent::Type::Tube:
        light.type = static_cast<uint32_t>(LightType::Tube);
        light.tangent = transform.right.NormalizedOr({1.0f, 0.0f, 0.0f});
        light.halfHeight = (std::max)(component.sourceLength, 0.0f) * LIGHT_HALF_SIZE;
        break;
    case LightComponent::Type::Area:
        light.type = static_cast<uint32_t>(LightType::Area);
        light.direction = transform.forward.NormalizedOr({0.0f, 0.0f, 1.0f});
        light.tangent = transform.right.NormalizedOr({1.0f, 0.0f, 0.0f});
        light.bitangent = transform.up.NormalizedOr({0.0f, 1.0f, 0.0f});
        light.halfWidth = (std::max)(component.areaWidth, MIN_AREA_LIGHT_SIZE) * LIGHT_HALF_SIZE;
        light.halfHeight = (std::max)(component.areaHeight, MIN_AREA_LIGHT_SIZE) * LIGHT_HALF_SIZE;
        // 面光源ではスポットの外側半角を使わないため、同じフィールドで両面照射を渡す。
        light.outerCos = component.areaTwoSided ? 1.0f : 0.0f;
        break;
    default:
        break;
    }
    return light;
}

int AppendLegacyLight(renderer::LightConstantsCB& output, LightComponent::Type type,
    const renderer::PunctualLightGPU& light)
{
    const bool pointSlotAvailable = output.pointLightCount < static_cast<int>(std::size(output.pointLights));
    if (type == LightComponent::Type::Point && pointSlotAvailable) {
        const int slot = output.pointLightCount++;
        output.pointLights[slot] = {light.position, light.range, light.color, light.intensity};
        return slot;
    }

    const bool spotSlotAvailable = output.spotLightCount < static_cast<int>(std::size(output.spotLights));
    if (type == LightComponent::Type::Spot && spotSlotAvailable) {
        const int spotIndex = output.spotLightCount++;
        output.spotLights[spotIndex] = {
            light.position, light.range, light.direction, light.innerCos, light.color, light.outerCos, light.intensity,
        };
        return renderer::kLegacySpotSlotBase + spotIndex;
    }
    return -1;
}

void AppendCookieCandidate(std::vector<LightCookieCandidate>& candidates, const Transform& transform,
    const LightComponent& component, size_t punctualIndex, int legacySlot, float cameraDistanceSquared)
{
    if (component.type != LightComponent::Type::Spot || component.cookiePath.empty()) {
        return;
    }
    candidates.push_back({
        .punctualIndex = punctualIndex,
        .legacySlot = legacySlot,
        .position = transform.worldPosition,
        .direction = transform.forward.NormalizedOr({0.0f, 0.0f, 1.0f}),
        .range = (std::max)(component.range, MIN_LIGHT_PROJECTION_RANGE),
        .outerCone = component.outerCone,
        .nearPlane = (std::max)(component.shadowNearPlane, MIN_LIGHT_PROJECTION_NEAR),
        .rotationRad = component.cookieRotation * DEGREES_TO_RADIANS,
        .path = component.cookiePath,
        .cameraDistanceSquared = cameraDistanceSquared,
    });
}

void AppendShadowCandidate(std::vector<PunctualShadowCandidate>& candidates, const Transform& transform,
    const LightComponent& component, float shadowDistance, size_t punctualIndex, int legacySlot,
    float cameraDistanceSquared, EntityID id)
{
    const bool castsShadow = component.castShadows && component.shadowStrength > 0.0f;
    if (!castsShadow) {
        return;
    }

    // 個別の上限は、カメラからライトの照射範囲までの余分な距離に適用する。
    // 複数の街灯をそれぞれ独立に判定し、照射範囲内の影と直接光を保つ。
    constexpr float SHADOW_FADE_FRACTION = 0.2f;
    float effectiveShadowDistance = shadowDistance;
    if (std::isfinite(component.shadowDistance) && component.shadowDistance > 0.0f) {
        effectiveShadowDistance = (std::min)(effectiveShadowDistance, component.shadowDistance);
    }
    const float limit = effectiveShadowDistance + component.range;
    if (!(cameraDistanceSquared <= limit * limit)) {
        return;
    }
    const float fadeWidth = effectiveShadowDistance * SHADOW_FADE_FRACTION;
    const float fadeStart = limit - fadeWidth;
    float visibility = 1.0f;
    if (fadeWidth > 0.0f && cameraDistanceSquared > fadeStart * fadeStart) {
        const float t = std::clamp((limit - std::sqrt(cameraDistanceSquared)) / fadeWidth, 0.0f, 1.0f);
        constexpr float SMOOTHSTEP_OFFSET = 3.0f;
        constexpr float SMOOTHSTEP_SCALE = 2.0f;
        visibility = t * t * (SMOOTHSTEP_OFFSET - SMOOTHSTEP_SCALE * t);
    }
    const float strength = std::clamp(component.shadowStrength, 0.0f, 1.0f) * visibility;
    if (!(strength > 0.0f)) {
        return;
    }

    // 点・球・管は全方位を 6 面で焼く。面光源はパネル正面に 1 枚を使う。
    using LightType = LightComponent::Type;
    constexpr float AREA_SHADOW_HALF_FOV_DEGREES = 75.0f;
    const bool needsCube = component.type == LightType::Point
        || component.type == LightType::Sphere || component.type == LightType::Tube;
    candidates.push_back({
        .punctualIndex = punctualIndex,
        .legacySlot = legacySlot,
        .stencilVolume = component.type == LightType::Point && component.shadowMode == LightComponent::ShadowMode::STENCIL_VOLUME,
        .needsCube = needsCube,
        .cacheStaticDepth = component.type == LightType::Spot && component.shadowMode == LightComponent::ShadowMode::CACHED_STATIC,
        .ownerKey = (static_cast<uint64_t>(id.generation) << 32) | (static_cast<uint64_t>(id.index) + 1u),
        .position = transform.worldPosition,
        .direction = needsCube ? math::Vector3{0.0f, -1.0f, 0.0f}
            : transform.forward.NormalizedOr({0.0f, 0.0f, 1.0f}),
        .range = (std::max)(component.range, MIN_LIGHT_PROJECTION_RANGE),
        .outerCone = component.type == LightType::Area ? AREA_SHADOW_HALF_FOV_DEGREES : component.outerCone,
        .nearPlane = (std::max)(component.shadowNearPlane, MIN_LIGHT_PROJECTION_NEAR),
        .bias = (std::max)(component.shadowBias, 0.0f),
        .strength = strength,
        .sourceRadius = (std::max)(component.sourceRadius, 0.0f),
        .cameraDistanceSquared = cameraDistanceSquared,
    });
}

void CollectComponentLights(Scene& scene, const renderer::Camera& camera,
    const renderer::RenderSettings& settings, bool rayTracingEnabled, RenderLightExtraction& output,
    std::vector<PunctualShadowCandidate>& shadowCandidates, std::vector<LightCookieCandidate>& cookieCandidates)
{
    // 所有オブジェクトの親階層まで有効かを確認し、シーンの並び順で採番する。
    for (EntityID id : scene.GetEntities<LightComponent>()) {
        const GameObject* owner = scene.GetGameObject(id);
        const LightComponent* component = scene.GetComponent<LightComponent>(id);
        if (!owner || !component || !owner->activeInHierarchy() || !component->enabled) {
            continue;
        }
        const Transform& transform = owner->transform;
        const math::Vector3 color = component->useColorTemperature
            ? renderer::ColorFromTemperature(component->colorTemperature) : component->color;

        // レイ用の入力はラスタの個数上限や影アトラスの空きに関係なく集める。
        if (rayTracingEnabled) {
            output.rayLights.push_back(MakeRayLight(scene, id, *owner, *component, color, settings.shadowEnabled));
        }
        if (component->type == LightComponent::Type::Directional) {
            SetDirectionalLight(output, id, transform, *component, color);
            continue;
        }

        // 固定長 CB と構造化バッファは、それぞれの上限まで収める。
        auto light = MakePunctualLight(transform, *component, color);
        const bool punctual = component->type == LightComponent::Type::Point || component->type == LightComponent::Type::Spot;
        if (punctual && id.index < (1u << 24) - 1u) {
            // Point / Spot が形状評価で使わない欄に、このスナップショット内の照合 ID を運ぶ。
            light.halfHeight = static_cast<float>(id.index + 1u);
        }
        const int legacySlot = AppendLegacyLight(output.lightData, component->type, light);
        const size_t punctualIndex = output.punctualLights.size();
        if (punctualIndex >= renderer::kMaxPunctualLights) {
            continue;
        }
        output.punctualLights.push_back(light);
        if (legacySlot >= 0) {
            output.legacySourceRadius[legacySlot] = light.halfWidth;
        }

        const float cameraDistanceSquared = (transform.worldPosition - camera.m_position).LengthSq();
        AppendCookieCandidate(cookieCandidates, transform, *component, punctualIndex, legacySlot, cameraDistanceSquared);
        AppendShadowCandidate(shadowCandidates, transform, *component, settings.shadow.punctualShadowDistance,
            punctualIndex, legacySlot, cameraDistanceSquared, id);
    }
}

}

RenderLightExtraction ExtractRenderLights(Scene& scene, const renderer::Camera& camera,
    const renderer::RenderSettings& settings, uint32_t atlasResolution, bool experimentalRayTracingEnabled, bool stencilSupported)
{
    return ExtractRenderLights(scene, camera, settings, atlasResolution, experimentalRayTracingEnabled, stencilSupported, nullptr);
}

RenderLightExtraction ExtractRenderLights(Scene& scene, const renderer::Camera& camera,
    const renderer::RenderSettings& settings, uint32_t atlasResolution, bool experimentalRayTracingEnabled,
    bool stencilSupported, renderer::PunctualShadowTileHistory* tileHistory)
{
    using namespace light_extraction_detail;

    RenderLightExtraction output{};
    output.rayLightsComplete = experimentalRayTracingEnabled;
    auto& lightData = output.lightData;
    lightData.lightDir       = { 0.0f, -1.0f, 0.5f };
    lightData.lightColor     = { 1.0f,  1.0f, 1.0f };
    lightData.lightIntensity = 1.0f;
    output.punctualLights.reserve(32);
    std::vector<PunctualShadowCandidate> shadowCandidates;
    std::vector<LightCookieCandidate> cookieCandidates;
    CollectComponentLights(scene, camera, settings, experimentalRayTracingEnabled, output, shadowCandidates, cookieCandidates);
    AppendParticleLights(scene, experimentalRayTracingEnabled, output);
    if (tileHistory && tileHistory->sceneGeneration != scene.GetRenderSceneGeneration()) {
        *tileHistory = {};
        tileHistory->sceneGeneration = scene.GetRenderSceneGeneration();
    }
    BuildPunctualShadowAtlas(shadowCandidates, settings, atlasResolution, output, stencilSupported, tileHistory);
    BuildLightCookieAtlas(cookieCandidates, output);
    ApplySkyLighting(scene, experimentalRayTracingEnabled, output);

    // ambientColor: Lit モードでは AMBIENT_SCALE 相当値、Unlit 系では白に上書き
    lightData.ambientColor = { 0.08f, 0.08f, 0.08f };
    if (settings.IsUnlit()) {
        lightData.ambientColor    = { 1.0f, 1.0f, 1.0f };
        lightData.lightIntensity  = 0.0f;
        lightData.pointLightCount = 0;
        lightData.spotLightCount  = 0;
        // 空も消灯する。分離前は lightIntensity=0 が空系シェーダーにも効いていたので、
        // Unlit 表示で空が黒く落ちる従来の挙動を skyDimmer 側で維持する。
        lightData.skyDimmer       = 0.0f;
    }

    return output;
}

}
