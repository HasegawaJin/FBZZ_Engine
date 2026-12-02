/// @file    RenderSystem.cpp
/// @brief   Scene から DrawCall を生成するオーケストレーター。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include "Engine/Rendering/RenderSystem.hpp"
#include <Graphics/Pipeline/Passes/RenderPassInjectionPoint.hpp>
#include <Graphics/Pipeline/Resources/RenderConstants.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include "Engine/Scene/Hierarchy/SceneUtils.hpp"
#include <Graphics/Renderer/View/OpaqueRenderPlan.hpp>
#include <Engine/Rendering/Extraction/RenderSceneExtractor.hpp>
#include "../Scene/Systems/Water/WaterfallFluidRuntime.hpp"
#include <Engine/Rendering/Extraction/Lighting/RenderLightExtractor.hpp>
#include <Graphics/Pipeline/Geometry/GeometryPipeline.hpp>
#include "Graphics/Renderer/Diagnostics/RenderDebugOverlay.hpp"
#include <Graphics/Pipeline/Capture/RenderPassCapture.hpp>
#include "Graphics/Renderer/Diagnostics/DebugDraw.hpp"
#include "Passes/Debug/DebugPasses.hpp"
#include <Physics/World/World.hpp>
#include "Passes/Geometry/SceneGeometryPasses.hpp"
#include "Passes/Geometry/SkinningOutputDemand.hpp"
#include <Core/Profiler/FrameTimeline.hpp>
#include "Extraction/MaterialDemandTrace.hpp"
#include "Extraction/RenderCandidateLease.hpp"
#include "Extraction/Lighting/RenderShadowPreparation.hpp"
#include "RenderViewSettings.hpp"
#include "Extraction/Lighting/RenderDirectionalShadowBake.hpp"
#include "../Scene/Systems/UI/CanvasGeometryGuard.hpp"
#include "Passes/PostProcess/UIPass.hpp"
#include <Engine/Rendering/Extraction/Effects/RenderCustomPostExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderDecalExtractor.hpp>
#include <Graphics/Passes/Geometry/GeometryPasses.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Pipeline/Geometry/InstanceBatch.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include "Passes/Debug/SelectionPasses.hpp"
#include "Engine/Core/Platform/Application.hpp"
#include "Engine/Core/Timing/Time.hpp"
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include "Engine/Core/Diagnostics/Logger.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/Scripting/ScriptComponent.hpp"
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include "Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp"
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include "Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp"
#include "Engine/Asset/AssetManager.hpp"
#include "Graphics/Renderer/IRenderer.hpp"
#include "Graphics/Renderer/View/Camera.hpp"
#include "Graphics/Renderer/Diagnostics/PipelineDiagnostics.hpp"
#include "Graphics/Renderer/View/Lighting/LightSystem.hpp"
#include "Engine/Rendering/Passes/RenderPipeline.hpp"
#include "Graphics/Renderer/Resources/ResourceManager.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/Renderer/Geometry/SkinningPolicy.hpp>
#include "Engine/Asset/Animation/Rig/Skeleton.hpp"
#include <Engine/Profiler/ProfileScope.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::scene {
namespace cpu_trace = renderer::cpu_trace;

static_assert(asset::MAX_SKINNING_BONES == renderer::RENDER_SKINNING_BONES);

namespace {

/// @note 要求フィルターは実際の収録に先行し、スコープは収録中のフィルターで絞り込む。
bool CollectFrameGeometryDiagnostics()
{
    if (!profiler::Profiler::IsEnabled()) {
        return false;
    }
    const auto filter = profiler::Profiler::GetRequestedCaptureFilter();
    return filter.scope == "RenderSystem::FrameGeometry"
        && (filter.category.empty() || filter.category == "Rendering");
}
/// @note ScriptComponent があれば状態を問わず、描画コールバックによる変更を見込んで共有を避ける。
/// @note スクリプトがない場合も Canvas の状態を確認する。
bool CanShareFrameGeometry(Scene& scene)
{
    const bool diagnostics = CollectFrameGeometryDiagnostics();
    std::optional<profiler::ProfileScope> scriptProfile;
    if (diagnostics) scriptProfile.emplace(
        profiler::ProfilerMarker("RenderSystem::FrameGeometry::ScriptGuard", "Rendering"));
    if (!scene.GetEntities<ScriptComponent>().empty()) {
        return false;
    }
    scriptProfile.reset();
    std::optional<profiler::ProfileScope> canvasProfile;
    if (diagnostics) canvasProfile.emplace(
        profiler::ProfilerMarker("RenderSystem::FrameGeometry::CanvasGuard", "Rendering"));
    return canvas_geometry_detail::CanShareCanvasFrameGeometry(scene);
}

struct ViewShadowPreparation {
    renderer::ShadowBounds bounds;
    renderer::PreparedShadows shadows;
    uint32_t staticMask = 0;
    uint32_t reuseMask = 0;
};

ViewShadowPreparation PrepareViewShadows(Scene& scene, renderer::IRenderer& renderer,
    renderer::ResourceManager& resources, const renderer::Camera& camera, const renderer::RenderSettings& rs,
    const renderer::RenderSharedResources& shared, renderer::RenderViewResources& viewTargets,
    const RenderLightExtraction& lighting, const math::Vector3& lightDir, fbzz::LayerMask cullingMask)
{
    ViewShadowPreparation result;
    bool skinningReadAhead = false;
    if (renderer::UseSkinningWaitOptimization() && renderer::UseOwnedSkinningBatch()
        && resources.Get(shared.skinningComputeCS) && resources.Get(shared.skinningCB)) {
        const auto skinned = scene.GetEntities<SkinnedMeshRenderer>();
        const bool hasWarmSkinning = std::any_of(skinned.begin(), skinned.end(), [&](EntityID id) {
            const auto* object = scene.GetGameObject(id);
            const auto* skin = scene.GetComponent<SkinnedMeshRenderer>(id);
            return object && object->activeInHierarchy() && skin && skin->enabled && skin->lodVisible
                && skin->gpuSkinnedThisFrame && skin->model && skin->skinnedBufferModel == skin->model;
        });
        if (hasWarmSkinning) {
            skinningReadAhead = renderer::TryStartOwnedSkinningReadAhead(renderer);
        }
    }
    // 行列は影無効でもネイティブ・材質・粒子・体積光へ公開するため、パスの設定で省略しない。
    auto& shadowBounds = result.bounds;
    shadowBounds = shadow_preparation_detail::ResolveSceneBounds(scene, cullingMask);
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
    // 遅延ディスクリプターをスキニング側が参照し得るため、GPU 資源を操作する前に先行処理を完了させる。
    if (skinningReadAhead) {
        renderer::FinishOwnedSkinningReadAhead(renderer);
    }
    auto& shadowAtlas = viewTargets.staticShadowAtlas;
    auto& shadowCaches = viewTargets.shadowCascadeCaches;
    if (requestFarCache) {
        if (shadowAtlas.Ensure(resources, rs.shadow.mapResolution, rs.shadow.mapResolution, 0)) {
            shadowCaches = {};
        }
        if (resources.Get(resources.GetDepthTexture(shadowAtlas.Handle())) && resources.Get(shared.depthCopyShader)) {
            const renderer::FarShadowCacheKey key{scene.GetRenderSceneGeneration(), scene.GetHierarchyRevision(),
                shadowBounds.terrainRevision, (static_cast<uint64_t>(cachedLight.generation) << 32u) | cachedLight.index,
                cullingMask};
            for (int index = std::min(2, shadows.count - 1); index < shadows.count; ++index) {
                result.staticMask |= 1u << index;
                if (renderer::PrepareShadowCascadeCache(shadowCaches[index], shadows, camera, lightDir, key,
                        Time::frameCount, index)) {
                    result.reuseMask |= 1u << index;
                }
            }
        } else {
            shadowAtlas.Release(resources);
            shadowCaches = {};
            shadows = renderer::PrepareShadows(camera, rs, shadowBounds, lightDir,
                lighting.dirShadowDistance, lighting.dirShadowBias);
        }
    } else if (shadowAtlas.IsValid()) {
        shadowAtlas.Release(resources);
        shadowCaches = {};
    }
    return result;
}

template<typename Callback>
void ForEachActiveRenderScript(Scene& scene, Callback&& callback)
{
    for (EntityID id : scene.GetEntities<ScriptComponent>()) {
        auto* sc = scene.GetComponent<ScriptComponent>(id);
        auto* go = scene.GetGameObject(id);
        if (!sc || !go || !go->activeInHierarchy()) {
            continue;
        }
        for (auto& entry : sc->scripts) {
            if (!entry.script || !entry.script->enabled) {
                continue;
            }
            entry.script->SetContext(&scene, go);
            callback(*entry.script);
        }
    }
}

void PrepareViewEnvironment(RenderPassContext& passCtx, renderer::RenderViewResources& viewTargets,
    IblSource activeIblSource, float screenAoStrength, float screenContactShadowStrength)
{
    auto& scene = passCtx.scene;
    auto& resources = passCtx.resources;
    auto& passHandles = passCtx.handles;
    const auto& rs = passCtx.settings;
    auto& environmentResources = *passCtx.environmentResources;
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
    if (!rs.IsUnlit() && activeIblSource == IblSource::DynamicSky) {
        renderer::ExecuteSkyCapturePass(passCtx, Script::IsInPlayMode());
        renderer::ExecuteSkyLightBakePass(passCtx);
        if (environmentResources.HasBakedTextures()) {
            passHandles.iblIrradiance = environmentResources.skyIrradiance;
            passHandles.iblPrefilter  = environmentResources.skyPrefilter;
            dynamicIblReady = true;
            dynamicIblMipCount = static_cast<int>(environmentResources.prefilteredMipCount);
            passCtx.iblIrradiancePublication = {environmentResources.immutableIrradiance, environmentResources.immutableIblOwner,
                environmentResources.immutableIblEpoch};
            passCtx.iblPrefilterPublication = {environmentResources.immutablePrefilter, environmentResources.immutableIblOwner,
                environmentResources.immutableIblEpoch};
        }
    }

    // 局所 Reflection Probe はカメラが影響範囲内にいるとき、グローバル IBL より優先する。
    const auto reflectionProbeProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ReflectionProbeCapture", "Rendering"));
    material_demand_detail::CompleteBindings(passCtx);
    ExecuteSurfaceCapturePass(passCtx);
    if (auto* localProbe = rs.IsUnlit() ? nullptr : ExecuteReflectionProbeCapturePass(passCtx)) {
        reflectionProbeSelected = true;
        passHandles.iblIrradiance = localProbe->runtimeIrradiance;
        passHandles.iblPrefilter  = localProbe->runtimePrefilter;
        dynamicIblReady = true;
        reflectionProbeIntensity = localProbe->intensity;
        dynamicIblMipCount = static_cast<int>(localProbe->runtimePrefilterMipCount);
        passCtx.iblIrradiancePublication = {};
        passCtx.iblPrefilterPublication = {};
        if (localProbe->runtimeImmutablePublished) {
            passCtx.iblIrradiancePublication = {localProbe->runtimePublishedIrradiance, localProbe->runtimePublicationOwner,
                localProbe->runtimePublicationEpoch};
            passCtx.iblPrefilterPublication = {localProbe->runtimePublishedPrefilter, localProbe->runtimePublicationOwner,
                localProbe->runtimePublicationEpoch};
        }
    }

    profiler::Profiler::EndScope(reflectionProbeProfile);

    const auto advancedConstantsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::AdvancedConstants", "Rendering"));
    const ActiveWeather weather = FindActiveWeather(scene);
    renderer::PrepareAdvancedConstants(passCtx, viewTargets,
        { dynamicIblReady, reflectionProbeIntensity, dynamicIblMipCount,
          screenAoStrength, screenContactShadowStrength,
          weather.wetness, weather.darkening, weather.puddleAmount, reflectionProbeSelected },
        [&](renderer::AdvancedGraphicsCB& agData) {
            FBZZ_PROFILE_SCOPE("RenderSystem::LightProbeBake");
            material_demand_detail::CompleteBindings(passCtx);
            const LightProbeVolumeSelection gi = ExecuteLightProbeBakePass(passCtx, agData);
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
    profiler::Profiler::EndScope(environmentProfile);
    profiler::frame_timeline::End(environmentTimeline);
}

/// @pre パイプラインの実行が終わるまで passCtx と scriptGizmoCapture は有効であること。
const char* ObjectMaskDisabledReason(const renderer::RenderViewResources& view,
    const renderer::RenderSharedResources& shared, const renderer::RenderSettings& settings)
{
    if (!view.objectMask.IsValid()) {
        return "objectMaskRT 未作成";
    }
    if (!shared.selectionMaskPso.IsValid()) {
        return "selectionMaskPso 未作成";
    }
    if (!shared.objectMaskShader.IsValid() && !shared.objectMaskSkinnedShader.IsValid()) {
        return "Pipeline/Mask のシェーダーが両方とも読めない";
    }
    if (settings.objectMaskRequests.empty()) {
        return "申告が 1 件も届いていない (RenderSettings の実体違い)";
    }
    for (const auto& request : settings.objectMaskRequests) {
        if (renderer::IsObjectMaskRequestLive(request, Time::frameCount)) {
            return nullptr;
        }
    }
    return "申告はあるが全部フレーム落ち (提出が描画より後)";
}

void AppendUISelectionMask(RenderPassContext& context)
{
    const auto& ui = *context.uiOptions;
    const auto width = ui.viewportWidth > 0.0f ? ui.viewportWidth : static_cast<float>(context.outputWidth);
    const auto height = ui.viewportHeight > 0.0f ? ui.viewportHeight : static_cast<float>(context.outputHeight);
    const RenderSelectionLookup selection(context.settings.selectedObjects);
    const auto& camera = context.camera;
    UISelectionMaskSystem(context.scene, context.renderer, context.resources, *ui.context, width, height,
        [&selection](GameObject& object) { return selection.Contains(object.GetID()); },
        camera.m_position, camera.m_rotation, camera.GetViewProjection(), ui.targetView);
}

/// @brief ユーザーの申告とコールバックを登録時にコピーし、描画時に当該ビューの文脈で実行する。
class UserRenderPass final : public IRenderPass {
public:
    explicit UserRenderPass(const UserRenderPassDesc& description) : m_description(description) {}
    std::string_view Name() const override { return m_description.name; }
    bool AllowCulling() const override { return m_description.allowCulling; }

    void Setup(renderer::PassBuilder& builder, const RenderPassContext&) const override
    {
        for (const auto& access : m_description.accesses) {
            builder.Declare(access);
        }
    }

    void Execute(renderer::PassResources&, RenderPassContext& context) override
    {
        if (m_description.execute) {
            m_description.execute(context);
        }
    }

private:
    UserRenderPassDesc m_description; ///< Scene 側の登録簿が変化しても有効な、このパスの実行内容。
};

void RegisterUserPasses(RenderPipeline& pipeline, Scene& scene, renderer::UserRenderPassInjectionPoint point)
{
    for (const auto& description : scene.GetUserRenderPasses()) {
        if (description.injectionPoint == point) {
            assert(!description.name.empty());
            pipeline.AddPass<UserRenderPass>(description);
        }
    }
}

void SetupScriptPasses(RenderPipeline& pipeline, RenderPassContext& context)
{
    material_demand_detail::CompleteBindings(context);
    ForEachActiveRenderScript(context.scene, [&pipeline, &context](Script& script) {
        script.ExecuteProfiledCallback(&Script::OnSetupRenderPasses, pipeline, context,
            ScriptCallbackKind::SETUP_RENDER_PASSES, "OnSetupRenderPasses");
    });
}

renderer::ViewPipelineExtensions MakeViewPipelineExtensions(
    RenderPipeline& pipeline, RenderPassContext& context, renderer::DebugDrawCapture& gizmos,
    const RenderSystemUIOptions* uiOptions)
{
    auto& scene = context.scene;
    renderer::ViewPipelineExtensions extensions;
    extensions.selectionMask = [&pipeline] { pipeline.AddPass<SelectionMaskPass>(); };
    extensions.selectionOutline = [&context](renderer::PassResources& resources) {
        ExecuteSelectionOutlinePass(resources, context);
    };
    extensions.begin = [&scene] { scene.ClearUserRenderPasses(); };
    extensions.setup = [&pipeline, &context] { SetupScriptPasses(pipeline, context); };
    extensions.userPasses = [&pipeline, &scene](renderer::UserRenderPassInjectionPoint point) {
        RegisterUserPasses(pipeline, scene, point);
    };
    extensions.depthDebug = [&pipeline, &context, &gizmos] {
        context.scene.TickScriptDebugDrawCommands(Time::deltaTime);
        CaptureScriptGizmos(context, gizmos);
        RegisterDepthDebugPasses(pipeline, gizmos);
    };
    extensions.overlayDebug = [&pipeline, &gizmos](const char* output) {
        RegisterOverlayDebugPasses(pipeline, output, gizmos);
    };
    if (uiOptions && uiOptions->enabled && uiOptions->context) {
        extensions.ui = [&pipeline] { pipeline.AddPass<UIPass>(); };
    }
    return extensions;
}

void ValidateReferencePoseBuffers(Scene& scene, renderer::ResourceManager& resources)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::SkinningResourceValidation");
    for (EntityID id : scene.GetEntities<SkinnedMeshRenderer>()) {
        const auto* smr = scene.GetComponent<SkinnedMeshRenderer>(id);
        if (smr && smr->model && !resources.Get(smr->model->referencePoseCB)) {
            smr->model->referencePoseCB = {};
        }
    }
}

/// @note 同じモデルの全インスタンスで 1 本のバインド姿勢パレットを共有する。
void PrepareReferencePoseBuffers(Scene& scene, renderer::ResourceManager& resources)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ReferencePoseBuffers");
    struct ReferencePoseData { math::Matrix4 bones[asset::MAX_SKINNING_BONES]; };

    // シェーダー読込後に候補を取り直し、資源確保をまたいで Component 配列を借用しない。
    detail::RenderCandidateLease candidateLease;
    auto& candidates = candidateLease.Entities();
    scene.CopyRendererEntities(candidates, Scene::RendererEntitySet::SKINNED);
    const auto sceneGeneration = scene.GetRenderSceneGeneration();
    for (EntityID id : candidates) {
        if (scene.GetRenderSceneGeneration() != sceneGeneration) {
            break;
        }
        const auto* smr = scene.GetComponent<SkinnedMeshRenderer>(id);
        if (!smr || !smr->model || !smr->model->skeleton || smr->model->referencePoseCB.IsValid()) {
            continue;
        }

        const auto* model = smr->model;
        const auto& refPose = model->skeleton->referencePose;
        if (refPose.empty()) {
            continue;
        }

        ReferencePoseData palette{};
        std::fill(std::begin(palette.bones), std::end(palette.bones), math::Matrix4::Identity());
        std::copy_n(refPose.begin(), (std::min)(refPose.size(), std::size(palette.bones)), palette.bones);

        const auto assetGeneration = asset::AssetManager::GetAssetGeneration();
        const auto resourceVersion = resources.GetResetVersion();
        const auto buffer = resources.CreateConstantBuffer(sizeof(palette));
        if (!buffer.IsValid() || resources.GetResetVersion() != resourceVersion) {
            continue;
        }

        // 確保中の再入でモデルが変わったり、別のパレットが先に公開されたりする。
        auto* current = scene.GetComponent<SkinnedMeshRenderer>(id);
        if (scene.GetRenderSceneGeneration() == sceneGeneration
            && asset::AssetManager::GetAssetGeneration() == assetGeneration
            && current && current->model == model && !current->model->referencePoseCB.IsValid()) {
            // 転送中に描画へ再入しても同じモデルの確保を繰り返さないよう、先にハンドルを公開する。
            current->model->referencePoseCB = buffer;
            resources.Update(buffer, &palette, sizeof(palette));
        } else {
            resources.Release(buffer);
        }
    }
}

/// @pre effects はビュー設定の所有するコピーで、シェーダー読込中のコールバックでも生存する。
void PrepareCustomPostProcessing(renderer::ResourceManager& resources,
    const std::vector<renderer::CustomPostProcessSettings>& effects,
    renderer::RenderPassHandles& passHandles, renderer::ViewPipelineOptions& options)
{
    const profiler::ProfileScope profile(profiler::ProfilerMarker("RenderSystem::CustomPostProcessSetup", "Rendering"));
    passHandles.customPostProcessShaders.resize(effects.size());
    // 同じ段の効果は RenderGraph の登録順に実行されるため、設定内の順番を保つ。
    options.customPostProcessIndices.reserve(effects.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(effects.size()); ++i) {
        const auto& custom = effects[i];
        if (!custom.enabled) {
            continue;
        }
        // 材質経由のシェーダーとテクスチャは、パスの実行時に解決する。
        if (!custom.shaderPath.empty()) {
            passHandles.customPostProcessShaders[i] = resources.LoadShader(custom.shaderPath);
        }
        if (!passHandles.customPostProcessShaders[i].IsValid() && custom.materialPath.empty()) {
            continue;
        }
        switch (custom.stage) {
        case renderer::CustomPassStage::AfterOpaque: options.customAfterOpaqueIndices.push_back(i); break;
        case renderer::CustomPassStage::SceneHDR:    options.customSceneHdrIndices.push_back(i);    break;
        case renderer::CustomPassStage::PostProcess: options.customPostProcessIndices.push_back(i); break;
        }
    }
    // マスクの読み取りパスがない場合、RenderGraph はマスク生成を省く。
    {
        static size_t sAfterOpaque = SIZE_MAX;
        static size_t sSceneHdr    = SIZE_MAX;
        static size_t sPostProcess = SIZE_MAX;
        if (options.customAfterOpaqueIndices.size() != sAfterOpaque
            || options.customSceneHdrIndices.size() != sSceneHdr
            || options.customPostProcessIndices.size() != sPostProcess) {
            sAfterOpaque = options.customAfterOpaqueIndices.size();
            sSceneHdr    = options.customSceneHdrIndices.size();
            sPostProcess = options.customPostProcessIndices.size();
            std::string names;
            for (const auto& custom : effects) {
                names += custom.name;
                names += custom.enabled ? "(on) " : "(off) ";
            }
            FBZZ_LOG_INFO("CustomPass: afterOpaque=%zu sceneHdr=%zu postProcess=%zu / %s",
                          sAfterOpaque, sSceneHdr, sPostProcess,
                          names.empty() ? "(効果なし)" : names.c_str());
        }
    }
}

void PublishDebugSnapshot(const renderer::RenderPipeline& pipeline, const RenderPassContext& passCtx,
    const renderer::RenderViewResources& viewTargets, bool graphExecuted, bool passViewerEnabled)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::DebugSnapshot");
    renderer::RenderDebugOverlay::Snapshot dbgSnap;
    dbgSnap.hdrRT           = viewTargets.hdr;
    dbgSnap.ldrRT           = viewTargets.ldr;
    dbgSnap.selectionMaskRT = viewTargets.selectionMask;
    dbgSnap.outlineRT       = viewTargets.outline;
    dbgSnap.gbufferRT       = viewTargets.gbuffer;
    dbgSnap.width           = viewTargets.width;
    dbgSnap.height          = viewTargets.height;
    dbgSnap.planDescription = pipeline.LastPlanDescription();
    for (const auto& profile : pipeline.LastReport().profiles) {
        dbgSnap.passTimings.push_back({ profile.name, profile.cpuMilliseconds });
    }

    // 遅延値は出自を保持し、別ビュー・旧 Plan・再生成前の資源へ帰属させない。
    dbgSnap.gpuCurrentView = graphExecuted ? pipeline.LastGpuProfilerView() : renderer::GpuProfilerViewMetadata{};
    dbgSnap.gpuProfiler = passCtx.renderer.GpuProfGetSnapshot();
    std::erase_if(dbgSnap.gpuProfiler.passes, [&](const auto& gp) {
        return !gp.available || !std::isfinite(gp.gpuMs) || gp.gpuMs < 0.0
            || gp.physicalFrameSerial != dbgSnap.gpuProfiler.physicalFrameSerial
            || gp.deviceEpoch != dbgSnap.gpuProfiler.deviceEpoch
            || !renderer::IsGpuProfilerViewCompatible(gp.metadata, dbgSnap.gpuCurrentView, 8u);
    });
    dbgSnap.gpuProfiler.available = dbgSnap.gpuProfiler.available && !dbgSnap.gpuProfiler.passes.empty();
    for (const auto& gp : dbgSnap.gpuProfiler.passes) {
        dbgSnap.gpuPassTimings.push_back({ gp.name, gp.gpuMs });
    }

    dbgSnap.renderStats.totalObjects    = passCtx.statsTotalObjects;
    dbgSnap.renderStats.frustumCulled   = passCtx.statsFrustumCulled;
    dbgSnap.renderStats.occlusionCulled = passCtx.statsOcclusionCulled;
    dbgSnap.renderStats.frustumCullingEnabled = passCtx.frustumCullingEnabled;
    dbgSnap.renderStats.occlusionCullingEnabled = passCtx.occlusionCullingEnabled;
    dbgSnap.renderStats.distanceCulled    = passCtx.statsDistanceCulled;
    dbgSnap.renderStats.smallObjectCulled = passCtx.statsSmallObjectCulled;
    dbgSnap.renderStats.gpuVisibilityUnknownObjects = passCtx.statsGpuVisibilityUnknownObjects;
    dbgSnap.renderStats.drawCalls       = passCtx.statsDrawCalls;
    dbgSnap.renderStats.vertexCount     = passCtx.statsVertexCount;
    dbgSnap.renderStats.triangleCount   = passCtx.statsTriangleCount;
    dbgSnap.renderStats.skinningVertexCount = passCtx.statsSkinningVertexCount;
    dbgSnap.renderStats.skinningDispatchCount = passCtx.statsSkinningDispatchCount;
    dbgSnap.renderStats.skinningPaletteUploadBytes = passCtx.statsSkinningPaletteUploadBytes;
    dbgSnap.renderStats.skinningPaletteUploads = passCtx.statsSkinningPaletteUploads;
    dbgSnap.renderStats.skinningDemandMode = passCtx.statsSkinningDemandMode;
    dbgSnap.renderStats.skinningDemandCandidates = passCtx.statsSkinningDemandCandidates;
    dbgSnap.renderStats.skinningDemandRequired = passCtx.statsSkinningDemandRequired;
    dbgSnap.renderStats.skinningDemandPrepared = passCtx.statsSkinningDemandPrepared;
    dbgSnap.renderStats.skinningDemandSubmitted = passCtx.statsSkinningDemandSubmitted;
    dbgSnap.renderStats.skinningDemandSkipped = passCtx.statsSkinningDemandSkipped;
    dbgSnap.renderStats.shadowDrawCalls     = passCtx.statsShadowDrawCalls;
    dbgSnap.renderStats.staticShadowUpdateMask = passCtx.staticShadowCache.updateMask;
    dbgSnap.renderStats.staticShadowReadyMask = passCtx.staticShadowCache.readyMask;
    dbgSnap.renderStats.shadowTriangleCount = passCtx.statsShadowTriangleCount;
    dbgSnap.renderStats.instancedBatches    = passCtx.statsInstancedBatches;
    dbgSnap.renderStats.instancedDrawsSaved = passCtx.statsInstancedDrawsSaved;

    renderer::RenderDebugOverlay::UpdateSnapshot(dbgSnap, passViewerEnabled);
}

}

RenderPipeline::~RenderPipeline()
{
    m_pipeline.BeginBuild();
    m_context.scene.ClearUserRenderPasses();
}

const renderer::ProjectRayQueryScene& RenderPipeline::RequestRayQueryScene()
{
    if (m_rayQueryScene.status == renderer::ProjectRayQueryStatus::NOT_REQUESTED) {
        auto& shared = m_context.resources.Rendering().Shared();
        m_rayQueryScene = renderer::PrepareProjectRayQueryScene(m_context, shared, true);
        m_rayQueryScene.DeclareResources(m_pipeline, m_context.resources);
    }
    return m_rayQueryScene;
}

void RenderSystem(Scene& scene,
                  renderer::IRenderer& renderer,
                  renderer::ResourceManager& resources,
                  const renderer::Camera& inputCamera,
                  renderer::ResourceHandle<renderer::RenderTargetTag> outputRT,
                  const renderer::RenderSettings* settings,
                  fbzz::LayerMask cullingMask,
                  const RenderSystemUIOptions* uiOptions,
                  const physics::World* physicsWorld,
                  const CameraCullingSettings* cullingSettings,
                  renderer::RenderPassCapture* capture,
                  RenderFrameGeometryCache* frameGeometry,
                  std::shared_ptr<renderer::SurfacePatchSelectionCacheOwner> surfacePatchPlans)
{
    FBZZ_PROFILE_SCOPE("RenderSystem");
    uint32_t viewKey = uiOptions ? static_cast<uint32_t>(uiOptions->targetView) + 1u : 0u;
    if (settings && settings->sequenceMovieSamplesPerDispatch) {
        viewKey = renderer::RenderSettings::SEQUENCE_MOVIE_VIEW;
    }
    auto timelineContext = profiler::frame_timeline::CurrentContext();
    timelineContext.viewId = viewKey;
    timelineContext.resourceFrameSerial = resources.FrameStamp();
    profiler::frame_timeline::ContextScope timelineViewContext(timelineContext);
    profiler::frame_timeline::Scope timelineView(profiler::frame_timeline::Event::VIEW);
    std::optional<profiler::frame_timeline::Scope> postTimeline;
    // 後続のローカル変数の破棄まで計測するため、実行時の計測と Cleanup を先に宣言する。
    cpu_trace::ViewScope cpuTrace(resources.GetInstanceId(), resources.GetResetVersion(), resources.FrameStamp(),
        scene.GetRenderSceneGeneration(), outputRT.id, outputRT.gen);

    std::optional<profiler::ProfileScope> cleanupProfile;
    const auto viewSettingsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ResolveViewSettings", "Rendering"));

    // 呼び出し側で指定しなければ、Standalone でもシーンのメインカメラの設定を使う。
    const CameraCullingSettings resolvedCulling =
        cullingSettings ? *cullingSettings : ResolveGameCullingSettings(scene);
    const auto viewSettings = render_view_detail::ResolveViewSettings(scene, inputCamera, settings);
    const auto& camera = viewSettings.camera;
    const auto& rs = viewSettings.settings;
    const auto activeIblSource = viewSettings.iblSource;
    profiler::Profiler::EndScope(viewSettingsProfile);

    const bool experimentalRayTracingEnabled = core::DeveloperMode::IsEnabled();

    // UI の通知は Script 後に確定する。描画資源の初期化失敗でも CPU 入力を止めない。
    if (uiOptions && uiOptions->enabled && uiOptions->context
        && uiOptions->targetView == UIRenderTargetView::GameViewport) {
        const auto* target = resources.Get(outputRT);
        const float width = uiOptions->viewportWidth > 0.0f ? uiOptions->viewportWidth
            : static_cast<float>(target ? target->GetWidth() : renderer.GetWidth());
        const float height = uiOptions->viewportHeight > 0.0f ? uiOptions->viewportHeight
            : static_cast<float>(target ? target->GetHeight() : renderer.GetHeight());
        UpdateUIInteraction(scene, *uiOptions->context,
            {width, height, uiOptions->mouseInCanvasSpace, camera.GetViewProjection(),
             camera.m_position, camera.m_rotation, uiOptions->gameplayInput,
             !outputRT.IsValid() || resources.GetDepthTexture(outputRT).IsValid()}, uiOptions->mousePressed);
    }

    const auto sharedResourcesProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::SharedResourceSetup", "Rendering"));
    auto& renderResources = resources.Rendering();
    renderResources.SetExperimentalRayTracingEnabled(experimentalRayTracingEnabled);
    auto& shared = renderResources.Shared();
    if (shared.Prepare(resources, rs)) {
        ReleaseSkinningComputeCaches();
        renderer::ReleaseInstanceBatchCaches(resources);
        ReleaseDecalMaterialCache();
        ReleaseCustomPassMaterialCache();
    }
    cpuTrace.SetViewId(viewKey);
    auto& viewTargets = renderResources.View(viewKey);
    profiler::Profiler::EndScope(sharedResourcesProfile);

    const auto viewResourcesProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ViewResourceSetup", "Rendering"));
    const uint32_t punctualShadowRes = (std::max)(rs.shadow.punctualMapResolution, 64u);
    // 比較時だけ、同じ描画設定で物理タイルを毎フレーム距離順に戻せる。
    static const bool stablePunctualShadowTiles = [] {
        const char* mode = std::getenv("FBZZ_PUNCTUAL_SHADOW_TILE_MODE");
        return !mode || std::string_view{mode} != "legacy";
    }();
    auto lighting = ExtractRenderLights(scene, camera, rs, punctualShadowRes, experimentalRayTracingEnabled,
        renderer.GetCapabilities().bindless, stablePunctualShadowTiles ? &viewTargets.punctualShadowTiles : nullptr);
    const bool viewResourcesReady = renderResources.PrepareView(viewTargets, renderer, outputRT, rs, lighting.stencilLight.w > 0.0f);
    profiler::Profiler::EndScope(viewResourcesProfile);
    if (!viewResourcesReady) {
        const auto failedPlan = renderer::PrepareViewRenderPlan(resources, renderer, rs,
            viewTargets, shared, {}, experimentalRayTracingEnabled);
        FBZZ_LOG_ERROR("RenderSystem: %s", renderer::DescribeRenderPlanReason(failedPlan.failureReason));
        return;
    }
    const uint32_t nativeW = viewTargets.nativeWidth;
    const uint32_t nativeH = viewTargets.nativeHeight;
    const bool needsUpscale = viewTargets.needsUpscale;
    auto& upscaleSrcRT            = viewTargets.upscaleSrc;
    auto& gtaoBlur                = viewTargets.gtaoBlur;
    auto& contactShadowResult     = viewTargets.contactShadowResult;
    ValidateReferencePoseBuffers(scene, resources);

    // ライト収集とシャドウ範囲計算はシーン全体を走査するため、独立して計測する。
    profiler::Profiler::BeginSample(
        profiler::ProfilerMarker("RenderSystem::LightingSetup", "Rendering"));

    const math::Vector3 lightDir = lighting.lightData.lightDir.Normalized();
    const auto shadowPreparation = PrepareViewShadows(scene, renderer, resources, camera, rs,
        shared, viewTargets, lighting, lightDir, cullingMask);
    const auto& shadows = shadowPreparation.shadows;
    auto& shadowAtlas = viewTargets.staticShadowAtlas;
    auto& shadowCaches = viewTargets.shadowCascadeCaches;

    renderer::RenderPassHandles passHandles{};
    renderResources.BindPassHandles(viewTargets, passHandles);
    renderer::ViewPipelineOptions pipelineOptions;
    pipelineOptions.renderPlan = renderer::PrepareViewRenderPlan(
        resources, renderer, rs, viewTargets, shared, passHandles, experimentalRayTracingEnabled);
    const auto& renderPlan = pipelineOptions.renderPlan;
    if (!renderPlan.IsValid()) {
        profiler::Profiler::EndSample();
        FBZZ_LOG_ERROR("RenderSystem: %s", renderer::DescribeRenderPlanReason(renderPlan.failureReason));
        return;
    }
    const auto& opaquePlan = renderPlan.rasterPlan;
    const bool screenSpaceReady = opaquePlan.HasScreenSpaceInputs();

    const bool ssaoEnabled =
        screenSpaceReady &&
        rs.postProcess.ambientOcclusion.enabled &&
        shared.ssaoShader.IsValid() &&
        shared.ssaoBlurShader.IsValid() &&
        viewTargets.ssaoRaw.IsValid() &&
        viewTargets.ssaoBlur.IsValid();

    const bool previewSelection = uiOptions && std::any_of(uiOptions->instancePreviews.begin(), uiOptions->instancePreviews.end(),
        [](const auto& preview) { return preview.erase && preview.data && !preview.data->placements.empty(); });
    const bool selectionOutlineEnabled =
        rs.showSelectionOutline && (!rs.selectedObjects.empty() || previewSelection) &&
        viewTargets.selectionMask.IsValid() && shared.selectionMaskPso.IsValid() &&
        shared.selectionOutlineShader.IsValid();

    // 要求のないビューでは全画面クリアを省き、無効化の理由を診断に残す。
    const char* objectMaskOffReason = ObjectMaskDisabledReason(viewTargets, shared, rs);
    const bool objectMaskEnabled = objectMaskOffReason == nullptr;
    {
        static const char* sLastReason = "";
        const char* reason = objectMaskEnabled ? "(有効)" : objectMaskOffReason;
        if (reason && reason != sLastReason) {
            sLastReason = reason;
            // 設定のコピー元を比較して、マスクの要求先と描画時の参照先を照合する。
            const void* readFrom = static_cast<const void*>(settings);
            const void* active   = static_cast<const void*>(
                core::Application::Get().GetActiveRenderSettings());
            FBZZ_LOG_INFO("ObjectMask: %s (requests=%zu / 読み手=%p 申告先=%p %s)",
                          reason, rs.objectMaskRequests.size(), readFrom, active,
                          readFrom == active ? "一致" : "不一致");
        }
    }

    // 描画設定を受け取った場合に限り、無効な設定の診断を変化時に記録する。
    if (settings != nullptr) {
        static std::string sLastInertReport;
        std::string report;
        for (const renderer::InertSetting& issue : renderer::CollectInertSettings(rs)) {
            report += issue.label;
            report += " / ";
        }
        if (report != sLastInertReport) {
            sLastInertReport = report;
            if (!report.empty()) {
                FBZZ_LOG_WARN("Pipeline: 有効ですが現在のパイプラインでは無視される設定があります "
                              "-> %s(Project Settings > Rendering > Pipeline を確認してください)",
                              report.c_str());
            }
        }
    }
    profiler::Profiler::EndSample();

    PrepareCustomPostProcessing(resources, rs.postProcess.customEffects, passHandles, pipelineOptions);

    PrepareReferencePoseBuffers(scene, resources);
    // LoadTexture が IBL テクスチャをキャッシュするため、ビューごとの参照解決で再読込しない。
    {
        FBZZ_PROFILE_SCOPE("RenderSystem::ResolveIblTextures");
        if (!rs.ibl.irradiancePath.empty()) {
            passHandles.iblIrradiance = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, rs.ibl.irradiancePath);
        }
        if (!rs.ibl.prefilterPath.empty()) {
            passHandles.iblPrefilter = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, rs.ibl.prefilterPath);
        }
    }
    const auto passContextProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::PassContextSetup", "Rendering"));
    // Reversed-Z の遠平面は z 行から直接抽出できる。通常 Z では w 行との差で遠距離の精度が落ちる。
    /// @see Docs/design/view-culling.md
    const math::Frustum cameraFrustum = math::Frustum::FromViewProjection(camera.GetGpuViewProjection());
    const math::Frustum lightFrustum  = math::Frustum::FromViewProjection(shadows.lightVP);
    renderer::OcclusionCuller occlusionCuller;

    RenderPassContext passCtx{
        scene, renderer, resources, camera, rs,
        outputRT, cullingMask, passHandles
    };
    // パッチ選択の借用期間中は値渡しの所有者が生存し、所有者がなければビュー内で選択する。
    renderer::SurfacePatchSelectionCacheOwner localSurfacePatchPlans;
    const auto surfacePatchLease = (surfacePatchPlans ? *surfacePatchPlans : localSurfacePatchPlans).Borrow(
        {resources.GetInstanceId(), resources.GetResetVersion(), scene.GetRenderSceneGeneration(),
         viewKey, outputRT.id, outputRT.gen}, passCtx.surfacePatchSelectionCache);
    passCtx.frustumCullingEnabled   = resolvedCulling.frustumCulling;
    passCtx.experimentalRayTracingEnabled = experimentalRayTracingEnabled;
    passCtx.occlusionCullingEnabled = resolvedCulling.occlusionCulling;
    passCtx.cullingBoundsPadding    = resolvedCulling.cullingBoundsPadding;
    passCtx.cullMaxDistance         = resolvedCulling.maxDrawDistance;
    passCtx.cullDistanceSpherical   = resolvedCulling.cullDistanceSpherical;
    passCtx.smallObjectScreenHeight = resolvedCulling.smallObjectScreenHeight;
    for (int i = 0; i < kCullLayerCount; ++i) {
        passCtx.cullLayerDistances[i] = resolvedCulling.layerCullDistances[i];
        if (resolvedCulling.layerCullDistances[i] > 0.0f) {
            passCtx.hasLayerCullDistances = true;
        }
    }
    // 極小オブジェクト判定の射影スケール 1 / tan(fovY / 2) をビュー単位で求める。
    passCtx.cullProjScaleY    = camera.GetProjectionMatrix().m[1][1];
    passCtx.cullOrthographic  =
        camera.m_projection == renderer::ProjectionMode::Orthographic;
    passCtx.cullCameraForward = camera.GetForward();
    passCtx.width                   = viewTargets.width;
    passCtx.height                  = viewTargets.height;

    passCtx.uiOptions               = uiOptions;
    passCtx.directionalShadowBakeEnabled = rs.shadowEnabled && lighting.dirShadowBakeLight != EntityID::INVALID;
    passCtx.staticShadowCache.atlas = shadowAtlas.Handle();
    passCtx.staticShadowCache.cascadeMask = shadowPreparation.staticMask;
    passCtx.staticShadowCache.reuseMask = shadowPreparation.reuseMask;
    for (int index = 0; index < shadows.count; ++index) {
        passCtx.staticShadowCache.contentKeys[index] = shadowCaches[index].contentKey;
    }

    // メッシュシェーダーではタイルごとに選ぶ簡略形状を維持する。通常の深度経路だけを静的キャッシュで再利用する。
    auto& punctualCacheAtlas = viewTargets.staticPunctualShadowAtlas;
    const auto localShadows = std::span{lighting.punctualShadowViews}.first(lighting.punctualShadowViewCount);
    const bool wantsPunctualCache = renderer.GetCapabilities().depthRegionClear
        && rs.geometryDrawMode != renderer::GeometryDrawMode::MESH_SHADER
        && std::any_of(localShadows.begin(), localShadows.end(), [](const auto& view) { return view.cacheStaticDepth; });
    if (wantsPunctualCache) {
        if (punctualCacheAtlas.Ensure(resources, punctualShadowRes, punctualShadowRes, 0)) {
            viewTargets.staticPunctualShadowReady = 0;
        }
        passCtx.staticPunctualShadowCache.atlas = punctualCacheAtlas.Handle();
        passCtx.staticPunctualShadowCache.reuseMask = viewTargets.staticPunctualShadowReady;
        passCtx.staticPunctualShadowCache.contentKeys = viewTargets.staticPunctualShadowKeys;
    } else if (punctualCacheAtlas.IsValid()) {
        punctualCacheAtlas.Release(resources);
        viewTargets.staticPunctualShadowReady = 0;
    }
    passCtx.outputWidth             = nativeW;
    passCtx.outputHeight            = nativeH;
    passCtx.chainOutputRT           = (needsUpscale && upscaleSrcRT.IsValid()) ? upscaleSrcRT : outputRT;
    renderer::PrepareViewJitter(passCtx, viewTargets);
    passCtx.selectionOutlineEnabled = selectionOutlineEnabled;
    passCtx.objectMaskEnabled      = objectMaskEnabled;
    // UI と 3D で選択マスクを共有し、UI の座標は出力先の実寸でクリップ空間へ変換する。
    if (selectionOutlineEnabled && uiOptions && uiOptions->enabled && uiOptions->context) {
        passCtx.appendUISelectionMask = [&passCtx] { AppendUISelectionMask(passCtx); };
    }
    // Scene から解決済みのライト・影・Cookie をまとめて描画入力へ渡す。
    lighting.lightVP = shadows.lightVP;
    lighting.lightView = shadows.lightView;
    lighting.lightEyePos = shadows.lightPos;
    lighting.shadowStrength = rs.shadowEnabled && lighting.dirCastShadows ? lighting.shadowStrength : 0.0f;
    lighting.shadowBiasNDC = shadows.cascades[0].biasNDC;
    lighting.shadowCascadeCount = shadows.count;
    std::copy_n(shadows.cascades, shadows.count, lighting.shadowCascades);
    lighting.punctualShadowResolution = punctualShadowRes;
    lighting.cloudShadowTime = Time::time;
    auto& lightingInput = static_cast<renderer::RenderLightingInput&>(lighting);
    static_cast<renderer::RenderLightingInput&>(passCtx) = std::move(lightingInput);
    renderer::PrepareViewPunctualLighting(passCtx, renderPlan, Time::frameCount);
    passCtx.isDeferred              = opaquePlan.UsesDeferredLighting();
    passCtx.ssaoEnabled             = ssaoEnabled;
    passCtx.gbufferDepthReady       = screenSpaceReady;

    // 前方描画用の AO スロットを GTAO と SSAO で共有する。
    // 遅延描画でも半透明などの前方描画には画面空間の遮蔽が必要。
    float screenAoStrength = 0.0f;
    float screenContactShadowStrength = 0.0f;

    if (screenSpaceReady && rs.IsGtaoActive() && gtaoBlur.IsValid()) {
        passCtx.screenAoTexture = gtaoBlur;
        // GTAO の出力は gtaoIntensity を織り込み済み。ここで再度掛けると二重になる。
        screenAoStrength = 1.0f;
    } else if (ssaoEnabled) {
        passCtx.screenAoTexture = viewTargets.ssaoBlur;
        screenAoStrength = rs.postProcess.ambientOcclusion.intensity;
    }
    if (screenSpaceReady && rs.contactShadow.enabled && contactShadowResult.IsValid()) {
        passCtx.screenContactShadowTexture = contactShadowResult;
        // 強度はマスク生成 CS 側で織り込み済み。ここは「適用するか」だけを決める。
        screenContactShadowStrength = 1.0f;
    }

    passCtx.cameraFrustum = &cameraFrustum;
    passCtx.lightFrustum = &lightFrustum;
    passCtx.occlusionCuller = &occlusionCuller;
    passCtx.physicsWorld = physicsWorld;
    passCtx.environmentResources = &shared.sEnvironmentResources;
    passCtx.froxelFogState = &viewTargets.froxelState;
    profiler::Profiler::EndScope(passContextProfile);

    // プローブも同じ入力を読むため、グラフ外の捕捉より前に変形と抽出を完了する。
    cpuTrace.SetPhase(cpu_trace::Phase::SKIN);
    skinning_demand_detail::GpuOutputDemandScope gpuOutputDemand(passCtx);
    {
        // 出力要求の件数を診断するときに、このビューの呼び出しを識別する。
        skinning_demand_detail::OutputDemandScope demandScope(passCtx);
        profiler::frame_timeline::Scope timelineSkinning(profiler::frame_timeline::Event::SKINNING);
        ExecuteSkinningComputePass(passCtx);
    }
    RequestWaterfallFluidForView(scene, camera, cameraFrustum, passCtx.height);
    cpuTrace.SetPhase(cpu_trace::Phase::EXTRACT);
    RenderFrameGeometryCache* reusableGeometry = frameGeometry;
    if (reusableGeometry && !CanShareFrameGeometry(scene)) {
        // ビュー間で描画入力を書き換え得る状態になったら次回抽出をやり直す。公開済みの入力は共有所有権を保持する。
        reusableGeometry->geometry.reset();
        reusableGeometry->deferredItemGeometry.reset();
        reusableGeometry = nullptr;
    }
    material_demand_detail::BindingDemandScope materialDemand(passCtx);
    {
        profiler::frame_timeline::Scope timelineExtract(profiler::frame_timeline::Event::EXTRACT);
        ExtractRenderScene(passCtx, reusableGeometry);
    }
    if (passCtx.directionalShadowBakeEnabled) {
        PrepareDirectionalShadowBakeForRender(passCtx, lighting.dirShadowBakeLight, shadowPreparation.bounds, lightDir,
            lighting.dirShadowBias, shadows);
    }
    cpuTrace.SetPhase(cpu_trace::Phase::ENVIRONMENT_PIPELINE);

    PrepareViewEnvironment(passCtx, viewTargets, activeIblSource, screenAoStrength, screenContactShadowStrength);

    const auto pipelineExtensionsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::PipelineExtensions", "Rendering"));
    auto& pipeline = viewTargets.pipeline;
    renderer::DebugDrawCapture scriptGizmoCapture;
    RenderPipeline registration(pipeline, passCtx);
    const auto extensions = MakeViewPipelineExtensions(registration, passCtx, scriptGizmoCapture, uiOptions);
    profiler::Profiler::EndScope(pipelineExtensionsProfile);
    renderer::BuildViewPipeline(pipeline, passCtx, viewTargets, shared, pipelineOptions, extensions);
    material_demand_detail::CompleteBindings(passCtx);

    {
        FBZZ_PROFILE_SCOPE("RenderSystem::ScriptPreRender");
        ForEachActiveRenderScript(scene, [](Script& script) {
            script.ExecuteProfiledCallback(&Script::OnPreRender, ScriptCallbackKind::PRE_RENDER, "OnPreRender");
        });
    }


    // GPU query 領域は renderer の物理フレームが所有する。ビュー開始で再初期化しない。
    {
        FBZZ_PROFILE_SCOPE("RenderSystem::GpuProfilerSetup");
        renderer.GpuProfCollect();

        pipeline.SetGpuProfilerHooks(
            [&](std::string_view name) { renderer.GpuProfBeginPass(name.data()); },
            [&](std::string_view name) { renderer.GpuProfEndPass(name.data()); }
        );
    }

    renderer::GpuProfilerViewMetadata gpuView;
    gpuView.applicationFrameSerial = resources.FrameStamp();
    gpuView.viewId = viewKey;
    gpuView.sceneGeneration = scene.GetRenderSceneGeneration();
    gpuView.resourceEpoch = resources.GetResetVersion();
    gpuView.outputId = outputRT.id;
    gpuView.outputGeneration = outputRT.gen;
    gpuView.width = viewTargets.width;
    gpuView.height = viewTargets.height;
    cpuTrace.SetPhase(cpu_trace::Phase::GRAPH);
    material_demand_detail::CompleteBindings(passCtx);
    bool graphExecuted = false;
    {
        profiler::frame_timeline::Scope timelineGraph(profiler::frame_timeline::Event::GRAPH);
        graphExecuted = pipeline.Execute(passCtx, capture, &gpuView, &viewTargets.renderPlan);
    }
    postTimeline.emplace(profiler::frame_timeline::Event::POST_CLEANUP);
    cpuTrace.SetPhase(cpu_trace::Phase::POST_CLEANUP);

    if (capture) {
        FBZZ_PROFILE_SCOPE("RenderSystem::CaptureFinish");
        capture->Finish(pipeline.LastReport(), renderer.GpuProfGetSnapshot(), pipeline.LastGpuProfilerView());
    }
    assert(graphExecuted);
    (void)graphExecuted;
    if (punctualCacheAtlas.IsValid()) {
        viewTargets.staticPunctualShadowReady = graphExecuted ? passCtx.staticPunctualShadowCache.publishedTileMask : 0;
        viewTargets.staticPunctualShadowKeys = passCtx.staticPunctualShadowCache.contentKeys;
    }
    if (shadowAtlas.IsValid()) {
        for (int index = 0; index < renderer::kMaxShadowCascades; ++index) {
            shadowCaches[index].valid = graphExecuted && (passCtx.staticShadowCache.readyMask & (1u << index));
            shadowCaches[index].contentKey = passCtx.staticShadowCache.contentKeys[index];
        }
    }
    // TAA が今回書いた履歴と、自動露出が処理したリセット世代を次の描画へ引き継ぐ。
    viewTargets.taa.flip                 = passHandles.taaFlip;
    viewTargets.exposureResetGeneration = passHandles.exposureResetGeneration;

    {
        FBZZ_PROFILE_SCOPE("RenderSystem::ScriptPostRender");
        ForEachActiveRenderScript(scene, [](Script& script) {
            script.ExecuteProfiledCallback(&Script::OnPostRender, ScriptCallbackKind::POST_RENDER, "OnPostRender");
        });
    }

    PublishDebugSnapshot(pipeline, passCtx, viewTargets, graphExecuted, rs.passViewerEnabled);
    cleanupProfile.emplace(profiler::ProfilerMarker("RenderSystem::Cleanup", "Rendering"));

}

}
