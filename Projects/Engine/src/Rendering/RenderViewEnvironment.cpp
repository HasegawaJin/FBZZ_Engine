/// @file    RenderViewEnvironment.cpp
/// @brief   環境マップを解決し、空・ミラー・プローブの照明を準備する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#include "RenderViewEnvironment.hpp"
#include "Passes/Geometry/SceneGeometryPasses.hpp"
#include "Extraction/RenderSceneMaterialDemand.hpp"
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyCapture.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::scene::render_view_detail {

void ResolveViewIblTextures(renderer::ResourceManager& resources, const renderer::RenderSettings& settings,
    renderer::RenderPassHandles& handles)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ResolveIblTextures");
    if (!settings.ibl.irradiancePath.empty()) {
        handles.iblIrradiance = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, settings.ibl.irradiancePath);
    }
    if (!settings.ibl.prefilterPath.empty()) {
        handles.iblPrefilter = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, settings.ibl.prefilterPath);
    }
}

void PrepareViewEnvironment(RenderPassContext& context, renderer::RenderViewResources& view,
    IblSource iblSource, float screenAoStrength, float screenContactShadowStrength)
{
    auto& scene = context.scene;
    auto& resources = context.resources;
    auto& passHandles = context.handles;
    const auto& rs = context.settings;
    auto& environmentResources = *context.environmentResources;
    // グラフの外で空を捕捉し、同じビューの照明が使う IBL を用意する。
    const auto environmentProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::EnvironmentSetup", "Rendering"));
    const auto environmentTimeline = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::ENVIRONMENT);
    bool dynamicIblReady = false;
    bool reflectionProbeSelected = false;
    float reflectionProbeIntensity = 1.0f;
    int dynamicIblMipCount = 0;
    // Unlit の消灯済み skyDimmer を共有キューブへ焼くと、別の Lit ビューも黒い照明を読む。
    /// @see Assets/Shaders/Material/Sky/Skydome.hlsl PSMain の skyDimmer。
    if (!rs.IsUnlit() && iblSource == IblSource::DynamicSky) {
        renderer::ExecuteSkyCapturePass(context, Script::IsInPlayMode());
        renderer::ExecuteSkyLightBakePass(context);
        if (environmentResources.HasBakedTextures()) {
            passHandles.iblIrradiance = environmentResources.skyIrradiance;
            passHandles.iblPrefilter  = environmentResources.skyPrefilter;
            dynamicIblReady = true;
            dynamicIblMipCount = static_cast<int>(environmentResources.prefilteredMipCount);
            context.iblIrradiancePublication = {environmentResources.immutableIrradiance, environmentResources.immutableIblOwner,
                environmentResources.immutableIblEpoch};
            context.iblPrefilterPublication = {environmentResources.immutablePrefilter, environmentResources.immutableIblOwner,
                environmentResources.immutableIblEpoch};
        }
    }

    // 局所 Reflection Probe はカメラが影響範囲内にいるとき、グローバル IBL より優先する。
    const auto reflectionProbeProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ReflectionProbeCapture", "Rendering"));
    material_demand_detail::CompleteBindings(context);
    if (auto* localProbe = rs.IsUnlit() ? nullptr : ExecuteReflectionProbeCapturePass(context)) {
        reflectionProbeSelected = true;
        passHandles.iblIrradiance = localProbe->runtimeIrradiance;
        passHandles.iblPrefilter  = localProbe->runtimePrefilter;
        dynamicIblReady = true;
        reflectionProbeIntensity = localProbe->intensity;
        dynamicIblMipCount = static_cast<int>(localProbe->runtimePrefilterMipCount);
        context.iblIrradiancePublication = {};
        context.iblPrefilterPublication = {};
        if (localProbe->runtimeImmutablePublished) {
            context.iblIrradiancePublication = {localProbe->runtimePublishedIrradiance, localProbe->runtimePublicationOwner,
                localProbe->runtimePublicationEpoch};
            context.iblPrefilterPublication = {localProbe->runtimePublishedPrefilter, localProbe->runtimePublicationOwner,
                localProbe->runtimePublicationEpoch};
        }
    }

    profiler::Profiler::EndScope(reflectionProbeProfile);

    const auto advancedConstantsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::AdvancedConstants", "Rendering"));
    const ActiveWeather weather = FindActiveWeather(scene);
    renderer::PrepareAdvancedConstants(context, view,
        { dynamicIblReady, reflectionProbeIntensity, dynamicIblMipCount,
          screenAoStrength, screenContactShadowStrength,
          weather.wetness, weather.darkening, weather.puddleAmount, reflectionProbeSelected },
        [&](renderer::AdvancedGraphicsCB& agData) {
            FBZZ_PROFILE_SCOPE("RenderSystem::LightProbeBake");
            material_demand_detail::CompleteBindings(context);
            const LightProbeVolumeSelection gi = ExecuteLightProbeBakePass(context, agData);
            const LightProbeVolumeSelection::Entry* slots[2] = { &gi.inner, &gi.outer };
            for (int slot = 0; slot < 2; ++slot) {
                if (!slots[slot]->volume) {
                    continue;
                }
                FillLightProbeVolumeConstants(*slots[slot]->owner, *slots[slot]->volume, agData.probeVolumes[slot]);
                passHandles.lightProbeSH[slot] = slots[slot]->volume->runtimeVolume;
                passHandles.lightProbeVisibility[slot] = slots[slot]->volume->runtimeVisibility;
                if (const auto* visibility = resources.Get(passHandles.lightProbeVisibility[slot])) {
                    agData.probeVisibilityIndices[slot] = visibility->GetBindlessIndex();
                }
            }
            // 鏡面遮蔽の強度はビューにつき 1 つなので、内側のライトプローブを採用する。
            if (gi.inner.volume) {
                agData.probeSpecularOcclusion = std::clamp(gi.inner.volume->specularOcclusion, 0.0f, 1.0f);
            }
        });
    profiler::Profiler::EndScope(advancedConstantsProfile);

    // 鏡などの面撮影は、主ビューの IBL・天候・Light Probe Volume が確定してから撮り、材質の見え方を主ビューにそろえる。
    // 撮った像は主ビューのグラフより前に記録されるので、主ビューの鏡面は同じフレームの像を参照する。
    const auto surfaceCaptureProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::SurfaceCapture", "Rendering"));
    material_demand_detail::CompleteBindings(context);
    ExecuteSurfaceCapturePass(context, view.advancedGraphicsSnapshotValid ? &view.advancedGraphicsSnapshot : nullptr);
    profiler::Profiler::EndScope(surfaceCaptureProfile);
    profiler::Profiler::EndScope(environmentProfile);
    profiler::frame_timeline::End(environmentTimeline);
}

}
