/// @file    RenderSystem.cpp
/// @brief   Scene から DrawCall を生成するオーケストレーター。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include "Engine/Rendering/RenderSystem.hpp"
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include "Engine/Scene/Hierarchy/SceneUtils.hpp"
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <Engine/Rendering/RenderSceneSync.hpp>
#include "../Scene/Systems/Water/WaterfallFluidRuntime.hpp"
#include <Engine/Rendering/Extraction/Lighting/RenderLightExtractor.hpp>
#include "Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp"
#include "Graphics/RHI/Diagnostics/DebugDraw.hpp"
#include <Physics/World/World.hpp>
#include "Passes/Geometry/SceneGeometryPasses.hpp"
#include "Extraction/Skinning/SkinningOutputDemand.hpp"
#include <Core/Profiler/FrameTimeline.hpp>
#include "Extraction/MaterialDemandTrace.hpp"
#include "Extraction/Lighting/RenderShadowPreparation.hpp"
#include "RenderViewSettings.hpp"
#include "RenderViewEnvironment.hpp"
#include "Passes/RenderViewExtensions.hpp"
#include "Extraction/Lighting/RenderDirectionalShadowBake.hpp"
#include "Extraction/RenderSceneGeometryCache.hpp"
#include <Engine/Rendering/Extraction/Effects/RenderCustomPostExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderDecalExtractor.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/View/RenderDebugPublish.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "Engine/Application.hpp"
#include "Engine/Core/Timing/Time.hpp"
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Core/Logger/Logger.hpp>
#include "Engine/Scene/Scene.hpp"
#include "Graphics/RHI/IRenderer.hpp"
#include "Graphics/Frame/View/Camera.hpp"
#include "Graphics/Frame/Diagnostics/PipelineDiagnostics.hpp"
#include "Engine/Rendering/Passes/RenderPipeline.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cassert>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace fbzz::scene {
namespace cpu_trace = renderer::cpu_trace;

namespace {

/// @brief ビューごとに「前回出した診断」を覚え、変化したときだけログへ出すための記録。
struct ViewDiagnostics {
    std::string lastInertReport;               ///< 直近に報告した、現行パイプラインで無視される設定の一覧。
    const char* lastObjectMaskReason = "";     ///< 直近に報告した ObjectMask の無効化理由 (静的文字列を指す)。
};

/// @brief viewKey に対応する診断記録を返す。ビュー間で最後のメッセージを共有しない。
/// @note 描画は 1 スレッドで呼ばれる。ビューキーは少数のため、記録は解放しない。
ViewDiagnostics& DiagnosticsFor(uint32_t viewKey)
{
    static std::unordered_map<uint32_t, ViewDiagnostics> records;
    return records[viewKey];
}

}

void RenderSystem(Scene& scene,
                  renderer::IRenderer& renderer,
                  renderer::ResourceManager& resources,
                  const renderer::Camera& inputCamera,
                  renderer::ResourceHandle<renderer::RenderTargetTag> outputRT,
                  const renderer::RenderSettings* settings,
                  fbzz::LayerMask cullingMask,
                  const RenderSystemOptions& options)
{
    FBZZ_PROFILE_SCOPE("RenderSystem");
    // フレーム時間は呼び出しの先頭で Time から 1 度だけ写す。以降の抽出・パスは文脈の値だけを読む。
    const uint64_t frameCount = Time::frameCount;
    const float frameTime = Time::time;
    const float frameDeltaTime = Time::deltaTime;
    const float frameUnscaledDeltaTime = Time::unscaledDeltaTime;
    // 本体は従来の名前で読む。借用物は呼び出しの間だけ有効で、ここでは複製しない。
    const RenderSystemUIOptions* const uiOptions = options.ui;
    const physics::World* const physicsWorld = options.physicsWorld;
    const CameraCullingSettings* const cullingSettings = options.culling;
    renderer::RenderPassCapture* const capture = options.capture;
    RenderFrameGeometryCache* const frameGeometry = options.frameGeometry;
    const auto& surfacePatchPlans = options.surfacePatchPlans;
    const DebugViewSettings* const debugView = options.debugView;
    // 同期段。描画抽出・診断パスが読む材質・粒子・診断用コライダーを、抽出より前に 1 回だけ揃える (抽出とパスは同期しない)。
    SyncRenderSceneState(scene, debugView ? *debugView : DebugViewSettings{});
    uint32_t viewKey = uiOptions ? static_cast<uint32_t>(uiOptions->targetView) + 1u : 0u;
    if (settings && settings->sequenceMovieSamplesPerDispatch) {
        viewKey = renderer::RenderSettings::SEQUENCE_MOVIE_VIEW;
    }
    auto timelineContext = profiler::frame_timeline::CurrentContext();
    timelineContext.viewId = viewKey;
    timelineContext.resourceFrameSerial = resources.Lifetime().FrameStamp();
    profiler::frame_timeline::ContextScope timelineViewContext(timelineContext);
    profiler::frame_timeline::Scope timelineView(profiler::frame_timeline::Event::VIEW);
    std::optional<profiler::frame_timeline::Scope> postTimeline;
    // 後続のローカル変数の破棄まで計測するため、実行時の計測と Cleanup を先に宣言する。
    cpu_trace::ViewScope cpuTrace(resources.GetInstanceId(), resources.Lifetime().CurrentEpoch().GetGeneration(), resources.Lifetime().FrameStamp(),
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

    const bool experimentalFeaturesEnabled = core::DeveloperMode::IsEnabled();
    // 計画の解決と構築が同じ拡張の一覧を見るよう、呼び出しの先頭で 1 度だけ写しを借りる。
    const auto extensionSnapshot = RenderExtensionRegistry::Instance().Acquire();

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
             !outputRT.IsValid() || resources.RenderTargets().GetDepthTexture(outputRT).IsValid(),
             frameCount, frameUnscaledDeltaTime}, uiOptions->mousePressed);
    }

    const auto sharedResourcesProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::SharedResourceSetup", "Rendering"));
    auto& renderResources = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    renderResources.SetExperimentalFeaturesEnabled(experimentalFeaturesEnabled);
    if (renderResources.PrepareFrame(rs)) {
        ReleaseSkinningComputeCaches(resources);
        renderer::ReleaseInstanceBatchCaches(resources);
        ReleaseDecalMaterialCache();
        ReleaseCustomPassMaterialCache();
    }
    cpuTrace.SetViewId(viewKey);
    auto& viewTargets = renderResources.View(viewKey);
    profiler::Profiler::EndScope(sharedResourcesProfile);
    // 共通資源 (定数バッファ・既定の PSO・拡張の共有状態) の持ち主。機能ごとの持ち主は各パスが自分で引く。
    auto& shared = resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>();

    // ビューの準備 (1/3): スキニング用の資源をそろえ、ライトと影の入力を解決する。
    // 資源が用意できなければ、ここでこのビューの描画を打ち切る。
    PrepareViewSkinning(scene, renderer, resources);

    const auto viewResourcesProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ViewResourceSetup", "Rendering"));
    const uint32_t punctualShadowRes = (std::max)(rs.shadow.punctualMapResolution, 64u);
    auto lighting = ExtractRenderLights(scene, camera, rs, punctualShadowRes, experimentalFeaturesEnabled,
        renderer.GetCapabilities().bindless, renderer::ViewPunctualShadowHistory(viewTargets));
    const bool viewResourcesReady = renderResources.PrepareView(viewTargets, renderer, outputRT, rs, lighting.stencilLight.w > 0.0f);
    profiler::Profiler::EndScope(viewResourcesProfile);
    if (!viewResourcesReady) {
        const auto failedPlan = renderer::PrepareViewRenderPlan(resources, renderer, rs, viewTargets, {shared, {}}, {experimentalFeaturesEnabled, extensionSnapshot->graphics});
        FBZZ_LOG_ERROR("RenderSystem: %s", renderer::DescribeRenderPlanReason(failedPlan.failureReason));
        return;
    }
    const math::Vector3 lightDir = lighting.lightData.lightDir.Normalized();
    const auto shadowPreparation = shadow_preparation_detail::PrepareViewShadows(scene, renderer, resources, camera, rs,
        shared, viewTargets, lighting, lightDir, cullingMask, frameCount);
    const auto& shadows = shadowPreparation.shadows;

    // ビューの準備 (2/3): 影を用意したあと、パス資源のハンドルと描画計画を解決する。
    // 計画が成立しないビューは、理由をログへ出して描画しない。
    renderer::RenderPassHandles passHandles{};
    {
        FBZZ_PROFILE_SCOPE("RenderSystem::BindViewResources");
        renderResources.BindPassHandles(viewTargets, passHandles);
    }
    renderer::ViewPipelineOptions pipelineOptions;
    const auto& renderPlan = renderer::PrepareViewRenderPlan(resources, renderer, rs, viewTargets, {shared, passHandles}, {experimentalFeaturesEnabled, extensionSnapshot->graphics});
    if (!renderPlan.IsValid()) {
        FBZZ_LOG_ERROR("RenderSystem: %s", renderer::DescribeRenderPlanReason(renderPlan.failureReason));
        return;
    }
    // 要求のないビューでは全画面クリアを省き、無効化の理由を診断に残す。
    if (settings != nullptr) {
        std::string report;
        for (const renderer::InertSetting& issue : renderer::CollectInertSettings(rs)) {
            report += issue.label;
            report += " / ";
        }
        auto& lastInertReport = DiagnosticsFor(viewKey).lastInertReport;
        if (report != lastInertReport) {
            lastInertReport = report;
            if (!report.empty()) {
                FBZZ_LOG_WARN("Pipeline: some enabled settings are ignored by the current pipeline "
                              "-> %s(check Project Settings > Rendering > Pipeline)",
                              report.c_str());
            }
        }
    }
    renderer::PrepareCustomPostProcessing(resources, rs.postProcess.customEffects, passHandles, pipelineOptions, viewTargets.customPostProcessLog);

    PrepareReferencePoseBuffers(scene, resources);
    // Textures().Load が IBL テクスチャをキャッシュするため、ビューごとの参照解決で再読込しない。
    render_view_detail::ResolveViewIblTextures(resources, rs, passHandles);
    const auto passContextProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::PassContextSetup", "Rendering"));
    // Reversed-Z の遠平面は z 行から直接抽出できる。通常 Z では w 行との差で遠距離の精度が落ちる。
    /// @see Docs/design/view-culling.md
    const math::Frustum cameraFrustum = math::Frustum::FromViewProjection(camera.GetGpuViewProjection());
    renderer::OcclusionCuller occlusionCuller;

    // パス文脈の組み立て: 視錐台・カリング設定・診断表示・UI 設定を 1 つの文脈へ集める。
    // 以降の抽出とパスは、この文脈の値だけを読む。
    RenderViewInputs passCtx{
        scene, renderer, resources, camera, rs,
        outputRT, cullingMask, passHandles
    };
    // このビュー 1 回の実行結果 (統計・スキニングの受領票・静的影キャッシュの結果)。パスの入力 (passCtx) とは分けて持つ。
    renderer::RenderPassOutputs out;
    passCtx.debugDraw         = &viewTargets.debugDraw;
    passCtx.frameCount        = frameCount;
    passCtx.time              = frameTime;
    passCtx.deltaTime         = frameDeltaTime;
    passCtx.unscaledDeltaTime = frameUnscaledDeltaTime;
    // パッチ選択の借用期間中は値渡しの所有者が生存し、所有者がなければビュー内で選択する。
    renderer::SurfacePatchSelectionCacheOwner localSurfacePatchPlans;
    renderer::SurfacePatchSelectionCache surfacePatchExecutionCache;
    const auto surfacePatchLease = (surfacePatchPlans ? *surfacePatchPlans : localSurfacePatchPlans).Borrow(
        {resources.GetInstanceId(), resources.Lifetime().CurrentEpoch(), scene.GetRenderSceneGeneration(),
         viewKey, outputRT.id, outputRT.gen}, surfacePatchExecutionCache);
    passCtx.surfacePatchSelectionCache = &surfacePatchExecutionCache;
    passCtx.frustumCullingEnabled   = resolvedCulling.frustumCulling;
    passCtx.experimentalFeaturesEnabled = experimentalFeaturesEnabled;
    // 拡張が通常経路 (スキニングの省略・プローブ捕捉の予算) へ求める値は、設定と許可がそろったこの時点で決める。
    passCtx.extensionDemands = renderer::CollectExtensionDemands(extensionSnapshot->graphics, passCtx);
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

    passCtx.uiOptions               = uiOptions;
    // 診断表示は値で複製する。呼び出し元の寿命に依らず、未指定なら DebugViewSettings の既定値で描く。
    if (debugView) {
        passCtx.debugView = *debugView;
    }
    passCtx.directionalShadowBakeEnabled = rs.shadowEnabled && lighting.dirShadowBakeLight != EntityID::INVALID;
    passCtx.staticShadowCache = shadowPreparation.cache;
    renderer::PrepareViewPassContext(passCtx, viewTargets);
    const bool previewSelection = uiOptions && std::any_of(uiOptions->instancePreviews.begin(), uiOptions->instancePreviews.end(),
                                                   [](const auto& preview) { return preview.erase && preview.data && !preview.data->placements.empty(); });
    const auto screenEffects = renderer::PrepareScreenSpaceViewEffects(passCtx, viewTargets, previewSelection, frameCount);
    const char* objectMaskOffReason = screenEffects.objectMaskDisabledReason;
    {
        const char* reason = passCtx.objectMaskEnabled ? "(enabled)" : objectMaskOffReason;
        auto& lastReason = DiagnosticsFor(viewKey).lastObjectMaskReason;
        if (reason && reason != lastReason) {
            lastReason = reason;
            // 設定のコピー元を比較して、マスクの要求先と描画時の参照先を照合する。
            const void* readFrom = static_cast<const void*>(settings);
            const void* active   = static_cast<const void*>(
                core::Application::Get().GetActiveRenderSettings());
            FBZZ_LOG_INFO("ObjectMask: %s (requests=%zu / reader=%p declared=%p %s)",
                          reason, rs.objectMaskRequests.size(), readFrom, active,
                          readFrom == active ? "match" : "mismatch");
        }
    }

    // Scene から解決済みのライト・影・Cookie をまとめて描画入力へ渡す。
    lighting.shadowStrength = rs.shadowEnabled && lighting.dirCastShadows ? lighting.shadowStrength : 0.0f;
    lighting.punctualShadowResolution = punctualShadowRes;
    lighting.cloudShadowTime = frameTime;
    auto& lightingInput = static_cast<renderer::RenderLightingInput&>(lighting);
    renderer::PrepareViewLighting(passCtx, viewTargets, std::move(lightingInput), shadows, frameCount);
    passCtx.cameraFrustum = &cameraFrustum;
    passCtx.occlusionCuller = &occlusionCuller;
    passCtx.physicsWorld = physicsWorld;
    profiler::Profiler::EndScope(passContextProfile);

    // 抽出段 (3/3): スキニング、水の要求、Scene からの描画入力の抽出を順に行う。
    // プローブも同じ入力を読むため、グラフ外の捕捉より前に変形と抽出を完了する。
    cpuTrace.SetPhase(cpu_trace::Phase::SKIN);
    skinning_demand_detail::GpuOutputDemandScope gpuOutputDemand(passCtx, out, renderer);
    {
        // 出力要求の件数を診断するときに、このビューの呼び出しを識別する。
        skinning_demand_detail::OutputDemandScope demandScope(passCtx);
        profiler::frame_timeline::Scope timelineSkinning(profiler::frame_timeline::Event::SKINNING);
        ExecuteSkinningComputePass(passCtx, out, renderer);
    }
    RequestWaterfallFluidForView(scene, camera, cameraFrustum, passCtx.height);
    cpuTrace.SetPhase(cpu_trace::Phase::EXTRACT);
    auto* reusableGeometry = render_extraction_detail::ResolveSharedFrameGeometry(scene, frameGeometry);
    material_demand_detail::BindingDemandScope materialDemand(passCtx);
    {
        profiler::frame_timeline::Scope timelineExtract(profiler::frame_timeline::Event::EXTRACT);
        PrepareViewRenderInputs(passCtx, out, reusableGeometry);
    }
    if (passCtx.directionalShadowBakeEnabled) {
        PrepareDirectionalShadowBakeForRender(passCtx, lighting.dirShadowBakeLight, shadowPreparation.bounds, lightDir,
            lighting.dirShadowBias, shadows);
    }
    cpuTrace.SetPhase(cpu_trace::Phase::ENVIRONMENT_PIPELINE);

    // 環境の準備: IBL・AO・コンタクトシャドウの強度を抽出済みの入力から確定する。
    render_view_detail::PrepareViewEnvironment(passCtx, viewTargets, activeIblSource,
        screenEffects.ambientOcclusionStrength, screenEffects.contactShadowStrength);

    const auto pipelineExtensionsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::PipelineExtensions", "Rendering"));
    auto& pipeline = viewTargets.pipeline;
    renderer::DebugDrawCapture scriptGizmoCapture;
    RenderPipeline registration(pipeline, passCtx);
    auto extensions = render_view_detail::MakeViewPipelineExtensions(registration, passCtx, scriptGizmoCapture, uiOptions);
    // 登録簿の写しは、ビューの構築が終わるまで借りる。拡張を登録していなければ空で、拡張が足す処理は走らない。
    extensions.renderExtensions = extensionSnapshot->graphics;
    profiler::Profiler::EndScope(pipelineExtensionsProfile);
    // パイプライン構築: 登録済みの拡張を含めて、このビューのパスを並べる。
    renderer::BuildViewPipeline(pipeline, passCtx, viewTargets, shared, pipelineOptions, extensions);
    material_demand_detail::CompleteBindings(passCtx);

    // GPU query 領域は renderer の物理フレームが所有する。ビュー開始で再初期化しない。
    const auto gpuView = renderer::PrepareViewGpuProfiling(passCtx, renderer, viewTargets, viewKey, scene.GetRenderSceneGeneration());
    cpuTrace.SetPhase(cpu_trace::Phase::GRAPH);
    material_demand_detail::CompleteBindings(passCtx);
    bool graphExecuted = false;
    {
        profiler::frame_timeline::Scope timelineGraph(profiler::frame_timeline::Event::GRAPH);
        const renderer::GpuViewRecording gpuRecording{renderer, gpuView, viewTargets.renderPlan};
        renderer::SeedStaticShadowKeys(passCtx, out);
        graphExecuted = pipeline.Execute(passCtx, out, capture, &gpuRecording);
    }
    // 後始末: パスの取り込み・描画状態の確定・診断ビューの公開を行う。
    postTimeline.emplace(profiler::frame_timeline::Event::POST_CLEANUP);
    cpuTrace.SetPhase(cpu_trace::Phase::POST_CLEANUP);

    renderer::FinishViewPassCapture(renderer, viewTargets, capture);
    assert(graphExecuted);
    (void)graphExecuted;
    renderer::CommitViewRenderState(passCtx, out, viewTargets, graphExecuted);

    renderer::PublishRenderDebugView(passCtx, out, renderer, viewTargets, graphExecuted);
    cleanupProfile.emplace(profiler::ProfilerMarker("RenderSystem::Cleanup", "Rendering"));

}

}
