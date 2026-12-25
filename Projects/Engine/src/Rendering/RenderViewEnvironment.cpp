/// @file    RenderViewEnvironment.cpp
/// @brief   環境マップを解決し、空・ミラー・プローブの照明を準備する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#include "RenderViewEnvironment.hpp"
#include "Extraction/Environment/ActiveWeather.hpp"
#include "Passes/Geometry/SceneGeometryPasses.hpp"
#include "Extraction/RenderSceneMaterialDemand.hpp"
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyCapture.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>

namespace fbzz::scene::render_view_detail {

void ResolveViewIblTextures(renderer::ResourceManager& resources, const renderer::RenderSettings& settings,
    renderer::RenderEnvironmentState& environment)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ResolveIblTextures");
    if (!settings.ibl.irradiancePath.empty()) {
        environment.iblIrradiance = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, settings.ibl.irradiancePath);
    }
    if (!settings.ibl.prefilterPath.empty()) {
        environment.iblPrefilter = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, settings.ibl.prefilterPath);
    }
}

namespace {

/// @brief 環境準備で決まった IBL の状態。高度な定数の作成へ渡す。
struct ViewIblState {
    bool dynamicIblReady = false;
    float reflectionProbeIntensity = 1.0f;
    int dynamicIblMipCount = 0;
};

/// @brief 環境光の元にできる、有効な空をシーンが持つかを返す。
/// @note カメラが映すレイヤーは見ない。空を映さないビューも、シーンの空から焼いた環境光で照らす。
bool HasActiveSky(Scene& scene)
{
    const auto skies = scene.GetEntities<SkyRenderer>();
    return std::any_of(skies.begin(), skies.end(), [&scene](EntityID entity) {
        const auto* ownerObject = scene.GetGameObject(entity);
        const auto* sky = scene.GetComponent<SkyRenderer>(entity);
        return ownerObject && ownerObject->activeInHierarchy() && sky && sky->enabled;
    });
}

/// @brief 動的な空を捕捉して焼き、共有の IBL を採用する。
void CaptureDynamicSkyIbl(RenderViewInputs& context, IblSource iblSource, ViewIblState& ibl)
{
    auto& environmentResources = *context.environmentResources;
    // Unlit の消灯済み skyDimmer を共有キューブへ焼くと、別の Lit ビューも黒い照明を読む。
    /// @see Assets/Shaders/Material/Sky/Skydome.hlsl PSMain の skyDimmer。
    if (context.settings.IsUnlit() || iblSource != IblSource::DynamicSky) {
        return;
    }
    // 空の撮影と畳み込みは、共通部分と環境の状態 (公開先の environmentResources) だけを読む。
    const renderer::ViewCore core{context};
    renderer::ExecuteSkyCapturePass(core, context, Script::IsInPlayMode());
    renderer::ExecuteSkyLightBakePass(core, context);
    // 焼いたキューブは全シーンの共有で、直前に描いたシーンの空が残る。空を持たないシーンが使うと、開く順番で明るさが変わる。
    if (!environmentResources.HasBakedTextures() || !HasActiveSky(context.scene)) {
        return;
    }
    context.iblIrradiance = environmentResources.skyIrradiance;
    context.iblPrefilter  = environmentResources.skyPrefilter;
    ibl.dynamicIblReady = true;
    ibl.dynamicIblMipCount = static_cast<int>(environmentResources.prefilteredMipCount);
    context.iblIrradiancePublication = {environmentResources.immutableIrradiance, environmentResources.immutableIblOwner,
        environmentResources.immutableIblEpoch};
    context.iblPrefilterPublication = {environmentResources.immutablePrefilter, environmentResources.immutableIblOwner,
        environmentResources.immutableIblEpoch};
}

/// @brief カメラが影響範囲内にある局所 Reflection Probe を撮影し、グローバル IBL より優先して採用する。
void SelectLocalReflectionProbe(RenderViewInputs& context, ViewIblState& ibl)
{
    auto* localProbe = context.settings.IsUnlit() ? nullptr : ExecuteReflectionProbeCapturePass(context);
    if (!localProbe) {
        return;
    }
    context.iblIrradiance = localProbe->runtimeIrradiance;
    context.iblPrefilter  = localProbe->runtimePrefilter;
    ibl.dynamicIblReady = true;
    ibl.reflectionProbeIntensity = localProbe->intensity;
    ibl.dynamicIblMipCount = static_cast<int>(localProbe->runtimePrefilterMipCount);
    context.iblIrradiancePublication = {};
    context.iblPrefilterPublication = {};
    if (localProbe->runtimeImmutablePublished) {
        context.iblIrradiancePublication = {localProbe->runtimePublishedIrradiance, localProbe->runtimePublicationOwner,
            localProbe->runtimePublicationEpoch};
        context.iblPrefilterPublication = {localProbe->runtimePublishedPrefilter, localProbe->runtimePublicationOwner,
            localProbe->runtimePublicationEpoch};
    }
}

/// @brief ライトプローブを焼き、選ばれた内側・外側のボリュームを定数とバインドへ反映する。
void BakeLightProbeVolumes(RenderViewInputs& context, renderer::AdvancedGraphicsCB& agData)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::LightProbeBake");
    material_demand_detail::CompleteBindings(context);
    const LightProbeVolumeSelection gi = ExecuteLightProbeBakePass(context, agData);
    const LightProbeVolumeSelection::Entry* slots[2] = { &gi.inner, &gi.outer };
    for (int slot = 0; slot < 2; ++slot) {
        if (!slots[slot]->volume) {
            continue;
        }
        FillLightProbeVolumeConstants(*slots[slot]->owner, *slots[slot]->volume, agData.probeVolumes[slot]);
        context.lightProbeSH[slot] = slots[slot]->volume->runtimeVolume;
        context.lightProbeVisibility[slot] = slots[slot]->volume->runtimeVisibility;
        if (const auto* visibility = context.resources.Get(context.lightProbeVisibility[slot])) {
            agData.probeVisibilityIndices[slot] = visibility->GetBindlessIndex();
        }
    }
    // 鏡面遮蔽の強度はビューにつき 1 つなので、内側のライトプローブを採用する。
    if (gi.inner.volume) {
        agData.probeSpecularOcclusion = std::clamp(gi.inner.volume->specularOcclusion, 0.0f, 1.0f);
    }
}

} // namespace

void PrepareViewEnvironment(RenderViewInputs& context, renderer::RenderViewResources& view,
    IblSource iblSource, float screenAoStrength, float screenContactShadowStrength)
{
    auto& scene = context.scene;
    // グラフの外で空を捕捉し、同じビューの照明が使う IBL を用意する。
    const auto environmentProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::EnvironmentSetup", "Rendering"));
    const auto environmentTimeline = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::ENVIRONMENT);
    ViewIblState ibl;
    CaptureDynamicSkyIbl(context, iblSource, ibl);

    // 局所 Reflection Probe はカメラが影響範囲内にいるとき、グローバル IBL より優先する。
    const auto reflectionProbeProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ReflectionProbeCapture", "Rendering"));
    material_demand_detail::CompleteBindings(context);
    SelectLocalReflectionProbe(context, ibl);

    profiler::Profiler::EndScope(reflectionProbeProfile);

    const auto advancedConstantsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::AdvancedConstants", "Rendering"));
    const ActiveWeather weather = FindActiveWeather(scene);
    renderer::PrepareAdvancedConstants(context, view,
        { ibl.dynamicIblReady, ibl.reflectionProbeIntensity, ibl.dynamicIblMipCount,
          screenAoStrength, screenContactShadowStrength,
          weather.wetness, weather.darkening, weather.puddleAmount },
        [&](renderer::AdvancedGraphicsCB& agData) { BakeLightProbeVolumes(context, agData); });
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
