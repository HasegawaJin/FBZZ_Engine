/// @file    RenderShadowPreparation.cpp
/// @brief   Scene の境界と光源をビューの影の準備に渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#include "RenderShadowPreparation.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Rendering/Extraction/Lighting/RenderLightExtractor.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Graphics/Renderer/IRenderer.hpp>

namespace fbzz::scene::shadow_preparation_detail {

ViewShadowPreparation PrepareViewShadows(Scene& scene, renderer::IRenderer& renderer,
    renderer::ResourceManager& resources, const renderer::Camera& camera, const renderer::RenderSettings& rs,
    const renderer::RenderSharedResources& shared, renderer::RenderViewResources& viewTargets,
    const RenderLightExtraction& lighting, const math::Vector3& lightDir, fbzz::LayerMask cullingMask)
{
    const profiler::ProfileScope profile(profiler::ProfilerMarker("RenderSystem::LightingSetup", "Rendering"));
    ViewShadowPreparation result;
    // 行列は影無効でもネイティブ・材質・粒子・体積光へ公開するため、パスの設定で省略しない。
    auto& shadowBounds = result.bounds;
    shadowBounds = ResolveSceneBounds(scene, cullingMask);
    if (!shadowBounds.valid) {
        shadowBounds.center = camera.m_position + camera.GetForward() * 20.0f;
        shadowBounds.radius = 40.0f;
        shadowBounds.valid = true;
    }

    const auto cachedLight = lighting.dirCachedFarShadowLight;
    const bool requestFarCache = cachedLight.IsValid() && rs.shadowEnabled && rs.shadow.cascadeCount > 1
        && Script::IsInPlayMode() && renderer.GetCapabilities().depthRegionClear;
    auto& shadows = result.shadows;
    shadows = renderer::PrepareShadows(camera, rs, shadowBounds, lightDir,
        lighting.dirShadowDistance, lighting.dirShadowBias, requestFarCache);
    const renderer::FarShadowCacheKey key{scene.GetRenderSceneGeneration(), scene.GetHierarchyRevision(),
        shadowBounds.terrainRevision, (static_cast<uint64_t>(cachedLight.generation) << 32u) | cachedLight.index,
        cullingMask};
    {
        FBZZ_PROFILE_SCOPE("RenderSystem::DirectionalShadowCache");
        result.cache = renderer::PrepareViewDirectionalShadowCache(resources, camera, rs, shared, viewTargets,
            shadowBounds, lightDir, lighting.dirShadowDistance, lighting.dirShadowBias, shadows,
            requestFarCache ? &key : nullptr, Time::frameCount);
    }
    return result;
}

}
