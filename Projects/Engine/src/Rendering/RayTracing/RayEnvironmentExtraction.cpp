/// @file    RayEnvironmentExtraction.cpp
/// @brief   RayTracing 拡張が、環境光コンポーネントの生の HDR キューブから RT 用の環境入力を作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RayTracingExtraction.hpp"
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>

namespace fbzz::scene::ray_tracing_extraction_detail {

namespace {

/// @return 公開済みの環境キューブごとの CPU 放射輝度スナップショットを、ビューをまたいで共有するキャッシュ。
renderer::RayEnvironmentCache& EnvironmentCache()
{
    static renderer::RayEnvironmentCache cache;
    return cache;
}

} // namespace

void ExtractRayEnvironment(const ExtractionExtensionContext& context, renderer::RayEnvironmentInput& output)
{
    auto& rayEnvironmentCache = EnvironmentCache();
    // Global IBL と同じ component order/active 条件で同じ owner を選ぶ。
    for (const EntityID entity : context.scene.GetEntities<EnvironmentLightComponent>()) {
        const auto* ownerObject = context.scene.GetGameObject(entity);
        const auto* light = context.scene.GetComponent<EnvironmentLightComponent>(entity);
        if (!ownerObject || !ownerObject->activeInHierarchy() || !light || !light->enabled) {
            continue;
        }
        output.requested = light->source != IblSource::StaticDDS || !light->rawEnvironmentPath.empty();
        output.intensity = light->intensity;
        output.rotationRadians = light->rotationY * 0.017453292519943295f;
        if (light->source == IblSource::StaticDDS && !light->rawEnvironmentPath.empty()) {
            auto& resolver = asset::StreamedTextureResolver::Engine();
            if (const auto* texture = resolver.ResolveAsset(*context.resources, light->rawEnvironmentPath)) {
                output.rawTexture = texture->gpuHandle;
                output.pixels = rayEnvironmentCache.Load(texture->sourcePath, texture->gpuHandle,
                    resolver.ResolveContentRevision(*context.resources, light->rawEnvironmentPath), *context.resources);
                output.ready = output.pixels != nullptr;
            }
        }
        break;
    }
}

void ResetRayEnvironmentCache()
{
    EnvironmentCache().Reset();
}

} // namespace fbzz::scene::ray_tracing_extraction_detail
