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
#include "Extraction/ScenePassResources.hpp"
#include <Engine/Rendering/Extraction/Effects/RenderCustomPostExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderDecalExtractor.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/View/RenderDebugPublish.hpp>
#include <Graphics/Features/Pipeline/View/ViewGpuProfiling.hpp>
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

namespace {

/// @brief RenderSystem の 1 回の呼び出しが借りる入力と、呼び出しの先頭で 1 度だけ写したフレーム時間。
struct ViewCall {
    Scene& scene;                              ///< 描画入力の抽出元。
    renderer::IRenderer& renderer;             ///< 描画コマンドの送信先。
    renderer::ResourceManager& resources;      ///< GPU 資源の管理器。
    const RenderViewTarget& target;            ///< 出力先・描画設定・描画を許すレイヤー。
    const RenderSystemOptions& options;        ///< ビューごとの任意入力。
    uint64_t frameCount;                       ///< 呼び出しの先頭で写したフレーム番号。
    float time;                                ///< 呼び出しの先頭で写した経過時間 [秒]。
    float deltaTime;                           ///< 呼び出しの先頭で写したフレーム時間 [秒]。
    float unscaledDeltaTime;                   ///< 呼び出しの先頭で写した時間スケール適用前のフレーム時間 [秒]。
};

/// @brief ビューを区別する診断キーを返す。シーケンスムービーは専用のキーを使う。
uint32_t ResolveViewKey(const RenderSystemUIOptions* ui, const renderer::RenderSettings* settings)
{
    uint32_t viewKey = ui ? static_cast<uint32_t>(ui->targetView) + 1u : 0u;
    if (settings && settings->plan.sequenceMovieSamplesPerDispatch) {
        viewKey = renderer::RenderPlanSettings::SEQUENCE_MOVIE_VIEW;
    }
    return viewKey;
}

/// @brief Game ビューポートの UI へ、ポインター入力とカメラを渡して操作を更新する。
void UpdateViewUiInteraction(const ViewCall& call, const renderer::Camera& camera)
{
    const RenderSystemUIOptions* uiOptions = call.options.ui;
    if (!uiOptions || !uiOptions->enabled || !uiOptions->context
        || uiOptions->targetView != UIRenderTargetView::GameViewport) {
        return;
    }
    const auto outputRT = call.target.outputRT;
    const auto* target = call.resources.Get(outputRT);
    const float width = uiOptions->viewportWidth > 0.0f ? uiOptions->viewportWidth
        : static_cast<float>(target ? target->GetWidth() : call.renderer.GetWidth());
    const float height = uiOptions->viewportHeight > 0.0f ? uiOptions->viewportHeight
        : static_cast<float>(target ? target->GetHeight() : call.renderer.GetHeight());
    UpdateUIInteraction(call.scene, *uiOptions->context,
        {width, height, uiOptions->mouseInCanvasSpace, camera.GetViewProjection(),
         camera.m_position, camera.m_rotation, uiOptions->gameplayInput,
         !outputRT.IsValid() || call.resources.RenderTargets().GetDepthTexture(outputRT).IsValid(),
         call.frameCount, call.unscaledDeltaTime}, uiOptions->mousePressed);
}

/// @brief 新しいフレームの最初のビューで、フレーム単位のキャッシュを解放する。
void ReleaseCachesOnNewFrame(renderer::ResourceManager& resources, renderer::RenderResources& renderResources,
    const renderer::RenderSettings& rs)
{
    if (!renderResources.PrepareFrame(rs)) {
        return;
    }
    ReleaseSkinningComputeCaches(resources);
    renderer::ReleaseInstanceBatchCaches(resources);
    ReleaseDecalMaterialCache();
    ReleaseCustomPassMaterialCache();
}

/// @brief 現行パイプラインで無視される設定の一覧が変わったときだけ警告を出す。
void LogInertSettings(const renderer::RenderSettings& rs, uint32_t viewKey)
{
    std::string report;
    for (const renderer::InertSetting& issue : renderer::CollectInertSettings(rs)) {
        report += issue.label;
        report += " / ";
    }
    auto& lastInertReport = DiagnosticsFor(viewKey).lastInertReport;
    if (report == lastInertReport) {
        return;
    }
    lastInertReport = report;
    if (!report.empty()) {
        FBZZ_LOG_WARN("Pipeline: some enabled settings are ignored by the current pipeline "
                      "-> %s(check Project Settings > Rendering > Pipeline)",
                      report.c_str());
    }
}

/// @brief ObjectMask の有効・無効の理由が変わったときだけ、設定の読み元の照合結果と合わせてログへ出す。
void LogObjectMaskState(const char* reason, const renderer::RenderSettings& rs,
    const renderer::RenderSettings* settings, uint32_t viewKey)
{
    auto& lastReason = DiagnosticsFor(viewKey).lastObjectMaskReason;
    if (!reason || reason == lastReason) {
        return;
    }
    lastReason = reason;
    // 設定のコピー元を比較して、マスクの要求先と描画時の参照先を照合する。
    const void* readFrom = static_cast<const void*>(settings);
    const void* active   = static_cast<const void*>(
        core::Application::Get().GetActiveRenderSettings());
    FBZZ_LOG_INFO("ObjectMask: %s (requests=%zu / reader=%p declared=%p %s)",
                  reason, rs.selection.objectMaskRequests.size(), readFrom, active,
                  readFrom == active ? "match" : "mismatch");
}

/// @brief オクルージョン・距離・層別距離のカリング設定を文脈へ写す。
void ApplyDistanceCulling(RenderViewInputs& passCtx, const CameraCullingSettings& resolvedCulling)
{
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
}

/// @brief スキニングの計算パスを、出力要求の診断範囲とタイムライン計測の中で実行する。
void RunSkinningCompute(RenderViewInputs& passCtx, renderer::RenderPassOutputs& out, renderer::IRenderer& renderer)
{
    // 出力要求の件数を診断するときに、このビューの呼び出しを識別する。
    skinning_demand_detail::OutputDemandScope demandScope(passCtx);
    profiler::frame_timeline::Scope timelineSkinning(profiler::frame_timeline::Event::SKINNING);
    ExecuteSkinningComputePass(passCtx, out, renderer);
}

/// @brief ビューのタイムライン文脈を、現在の文脈へビュー番号と資源のフレーム番号を足して作る。
auto MakeTimelineContext(const ViewCall& call, uint32_t viewKey)
{
    auto timelineContext = profiler::frame_timeline::CurrentContext();
    timelineContext.viewId = viewKey;
    timelineContext.resourceFrameSerial = call.resources.Lifetime().FrameStamp();
    return timelineContext;
}

/// @brief ビュー 1 回の計測の範囲。後続のローカル変数の破棄まで計測するため、呼び出しの先頭で宣言して最後に破棄する。
struct ViewScopes {
    profiler::frame_timeline::ContextScope timelineViewContext;           ///< ビューのタイムライン文脈。
    profiler::frame_timeline::Scope timelineView{profiler::frame_timeline::Event::VIEW}; ///< ビュー全体のタイムライン区間。
    std::optional<profiler::frame_timeline::Scope> postTimeline;          ///< 後始末のタイムライン区間。グラフ実行後に開く。
    cpu_trace::ViewScope cpuTrace;                                        ///< CPU のフェーズ計測。
    std::optional<profiler::ProfileScope> cleanupProfile;                 ///< ローカル変数の破棄を計る区間。最後に開く。

    ViewScopes(const ViewCall& call, uint32_t viewKey)
        : timelineViewContext(MakeTimelineContext(call, viewKey))
        , cpuTrace(call.resources.GetInstanceId(), call.resources.Lifetime().CurrentEpoch().GetGeneration(),
              call.resources.Lifetime().FrameStamp(), call.scene.GetRenderSceneGeneration(),
              call.target.outputRT.id, call.target.outputRT.gen)
    {
    }
};

/// @brief ビューの準備段が読む、解決済みの入力と共有資源。
struct ViewEnv {
    const ViewCall& call;                                   ///< 呼び出しが借りる入力とフレーム時間。
    const renderer::Camera& camera;                         ///< 設定を解決したあとのカメラ。
    const renderer::RenderSettings& rs;                     ///< 解決済みの描画設定。
    renderer::RenderResources& renderResources;             ///< 描画資源の持ち主。
    renderer::RenderViewResources& viewTargets;             ///< このビューの資源。
    renderer::CommonRenderResources& shared;                ///< 共通資源の持ち主。
    const RenderExtensionSnapshot& extensionSnapshot;       ///< 呼び出しの先頭で借りた拡張の写し。
    const CameraCullingSettings& culling;                   ///< 解決済みのカリング設定。
    IblSource iblSource;                                    ///< ビューの IBL の供給元。
    bool experimentalFeaturesEnabled;                       ///< 実験機能が有効か。
    uint32_t viewKey;                                       ///< ビューを区別するキー。
};

/// @brief ビューの準備段が決めた、ライト・影・パイプライン設定。
struct ViewPrepared {
    RenderLightExtraction lighting;                                  ///< Scene から解決したライト。
    shadow_preparation_detail::ViewShadowPreparation shadowPreparation; ///< 方向ライトの影の準備結果。
    math::Vector3 lightDir;                                          ///< 正規化済みの方向ライトの向き。
    uint32_t punctualShadowRes = 0;                                  ///< 点・スポットライトの影の解像度。
    renderer::ViewPipelineOptions pipelineOptions;                   ///< パイプラインの構築設定。
};

/// @brief ライトと影を解決し、ビューごとの資源と描画計画を用意する。
/// @return 資源か計画が成立せずこのビューを描画できないとき false。理由はログへ出す。
bool PrepareViewStage(const ViewEnv& env, ViewPrepared& prepared)
{
    const ViewCall& call = env.call;
    const auto viewResourcesProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ViewResourceSetup", "Rendering"));
    prepared.punctualShadowRes = (std::max)(env.rs.shadow.punctualMapResolution, 64u);
    prepared.lighting = ExtractRenderLights(call.scene, env.camera, env.rs, prepared.punctualShadowRes,
        env.experimentalFeaturesEnabled,
        PunctualShadowOptions{ call.renderer.GetCapabilities().bindless, renderer::ViewPunctualShadowHistory(env.viewTargets) });
    const bool viewResourcesReady = env.renderResources.PrepareView(env.viewTargets, call.renderer, call.target.outputRT,
        env.rs, prepared.lighting.stencilLight.w > 0.0f);
    profiler::Profiler::EndScope(viewResourcesProfile);
    if (!viewResourcesReady) {
        const auto failedPlan = renderer::PrepareViewRenderPlan(call.resources, call.renderer, env.rs, env.viewTargets,
            {env.shared}, {env.experimentalFeaturesEnabled, env.extensionSnapshot.graphics});
        FBZZ_LOG_ERROR("RenderSystem: %s", renderer::DescribeRenderPlanReason(failedPlan.failureReason));
        return false;
    }
    prepared.lightDir = prepared.lighting.lightData.lightDir.Normalized();
    prepared.shadowPreparation = shadow_preparation_detail::PrepareViewShadows(
        { call.scene, call.renderer, call.resources, env.camera, env.rs, env.shared, env.viewTargets, prepared.lighting,
          prepared.lightDir, call.target.cullingMask, call.frameCount });
    // ビューの準備 (2/3): 影を用意したあと、ビューごとの資源と描画計画を解決する。
    // 計画が成立しないビューは、理由をログへ出して描画しない。
    {
        FBZZ_PROFILE_SCOPE("RenderSystem::BindViewResources");
        env.renderResources.PrepareViewResources(env.viewTargets);
    }
    const auto& renderPlan = renderer::PrepareViewRenderPlan(call.resources, call.renderer, env.rs, env.viewTargets,
        {env.shared}, {env.experimentalFeaturesEnabled, env.extensionSnapshot.graphics});
    if (!renderPlan.IsValid()) {
        FBZZ_LOG_ERROR("RenderSystem: %s", renderer::DescribeRenderPlanReason(renderPlan.failureReason));
        return false;
    }
    return true;
}

/// @brief パス文脈へ、デバッグ描画・フレーム時間・錐台カリングの有無・実験機能の許可を写す。
void InitPassContextFrame(RenderViewInputs& passCtx, const ViewEnv& env, bool frustumCulling)
{
    passCtx.debugDraw         = &env.viewTargets.debugDraw;
    passCtx.frameCount        = env.call.frameCount;
    passCtx.time              = env.call.time;
    passCtx.deltaTime         = env.call.deltaTime;
    passCtx.unscaledDeltaTime = env.call.unscaledDeltaTime;
    passCtx.frustumCullingEnabled   = frustumCulling;
    passCtx.experimentalFeaturesEnabled = env.experimentalFeaturesEnabled;
}

/// @brief パス文脈へ、距離カリング・UI・診断表示・方向ライトの影の焼き込み・静的影キャッシュを写して準備を完了する。
void FinishPassContext(RenderViewInputs& passCtx, const ViewEnv& env, const ViewPrepared& prepared,
    const CameraCullingSettings& resolvedCulling)
{
    ApplyDistanceCulling(passCtx, resolvedCulling);
    passCtx.gpuFrustumCulling = env.call.options.gpuFrustumCulling;
    passCtx.cullingStatsRequested = env.call.options.cullingStatsRequested;
    passCtx.uiOptions = env.call.options.ui;
    // 診断表示は値で複製する。呼び出し元の寿命に依らず、未指定なら DebugViewSettings の既定値で描く。
    if (env.call.options.debugView) {
        passCtx.debugView = *env.call.options.debugView;
    }
    passCtx.directionalShadowBakeEnabled = env.rs.shadow.enabled && prepared.lighting.dirShadowBakeLight != EntityID::INVALID;
    passCtx.staticShadowCache = prepared.shadowPreparation.cache;
    renderer::PrepareViewPassContext(passCtx, env.viewTargets);
}

/// @brief 削除プレビューを持つインスタンス配置が 1 つでもあるか。選択マスクの要否に使う。
bool HasInstanceErasePreview(const RenderSystemUIOptions* uiOptions)
{
    return uiOptions && std::any_of(uiOptions->instancePreviews.begin(), uiOptions->instancePreviews.end(),
        [](const auto& preview) { return preview.erase && preview.data && !preview.data->placements.empty(); });
}

/// @brief Scene から解決済みのライト・影・Cookie をまとめて描画入力へ渡し、判定ビュー・遮蔽カリング・物理世界を文脈へ載せる。
/// @note 判定ビュー (見えるかを決めるカメラの値) はここで 1 回だけ組み立てる。TAA のジッターは FinishPassContext で決まっている。
/// @see Docs/design/view-culling.md
void SubmitViewLighting(RenderViewInputs& passCtx, const ViewEnv& env, ViewPrepared& prepared,
    renderer::OcclusionCuller& occlusionCuller)
{
    auto& lighting = prepared.lighting;
    // 平行光源の影の供給者をここで 1 回だけ決め、影を描かないビューでは影の強さを 0 にする。
    passCtx.directionalProvider = env.rs.shadow.enabled && lighting.dirCastShadows
        ? renderer::DirectionalShadowProvider::SHADOW_MAP : renderer::DirectionalShadowProvider::NONE;
    if (passCtx.directionalProvider == renderer::DirectionalShadowProvider::NONE) {
        lighting.shadowStrength = 0.0f;
    }
    lighting.punctualShadowResolution = prepared.punctualShadowRes;
    lighting.cloudShadowTime = env.call.time;
    auto& lightingInput = static_cast<renderer::RenderLightingInput&>(lighting);
    renderer::PrepareViewLighting(passCtx, env.viewTargets, std::move(lightingInput),
        prepared.shadowPreparation.shadows, env.call.frameCount);
    // 検証用にカリングのカメラが渡されたときは、見えるかの判定 (視錐台・遮蔽) をそのカメラで行う (Scene View からゲームカメラのカリングを見る)。
    // 見え方 (距離・極小物・LOD・描画の行列) は描くカメラ (env.camera) のまま。
    passCtx.cullingView = renderer::MakeRenderCullingView(env.camera, env.call.options.cullingCamera,
        passCtx.taaJitterNdcX, passCtx.taaJitterNdcY);
    passCtx.occlusionCuller = &occlusionCuller;
    passCtx.physicsWorld = env.call.options.physicsWorld;
}

/// @brief パイプラインを実行する。GPU 計測の領域とグラフのタイムライン計測を張る。
/// @return グラフを実行できたか。
bool ExecuteViewGraph(RenderViewInputs& passCtx, renderer::RenderPassOutputs& out, const ViewEnv& env,
    cpu_trace::ViewScope& cpuTrace)
{
    const ViewCall& call = env.call;
    // GPU query 領域は renderer の物理フレームが所有する。ビュー開始で再初期化しない。
    const auto gpuView = renderer::PrepareViewGpuProfiling(passCtx, call.renderer, env.viewTargets, env.viewKey,
        call.scene.GetRenderSceneGeneration());
    cpuTrace.SetPhase(cpu_trace::Phase::GRAPH);
    material_demand_detail::CompleteBindings(passCtx);
    profiler::frame_timeline::Scope timelineGraph(profiler::frame_timeline::Event::GRAPH);
    const renderer::GpuViewRecording gpuRecording{call.renderer, gpuView, env.viewTargets.renderPlan};
    renderer::SeedStaticShadowKeys(passCtx, out);
    return env.viewTargets.pipeline.Execute(passCtx, out, call.options.capture, &gpuRecording);
}

/// @brief ログ出力・カスタムポストプロセス・参照ポーズなど、パス文脈の前に必要な資源を整える。
void PrepareViewPassResources(const ViewEnv& env, ViewPrepared& prepared)
{
    // 要求のないビューでは全画面クリアを省き、無効化の理由を診断に残す。
    if (env.call.target.settings != nullptr) {
        LogInertSettings(env.rs, env.viewKey);
    }
    renderer::PrepareCustomPostProcessing(env.call.resources, env.rs.postProcess.customEffects,
        env.viewTargets.customPostProcessShaders, prepared.pipelineOptions, env.viewTargets.customPostProcessLog);
    PrepareReferencePoseBuffers(env.call.scene, env.call.resources);
}

/// @brief パイプラインを構築して実行し、後始末 (取り込み・状態の確定・診断ビューの公開) まで行う。
void ExecuteViewPipeline(RenderViewInputs& passCtx, renderer::RenderPassOutputs& out, const ViewEnv& env,
    const ViewPrepared& prepared, ViewScopes& scopes)
{
    const ViewCall& call = env.call;
    const auto pipelineExtensionsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::PipelineExtensions", "Rendering"));
    auto& pipeline = env.viewTargets.pipeline;
    renderer::DebugDrawCapture scriptGizmoCapture;
    RenderPipeline registration(pipeline, passCtx);
    auto extensions = render_view_detail::MakeViewPipelineExtensions(registration, passCtx, scriptGizmoCapture, call.options.ui);
    // 登録簿の写しは、ビューの構築が終わるまで借りる。拡張を登録していなければ空で、拡張が足す処理は走らない。
    extensions.renderExtensions = env.extensionSnapshot.graphics;
    profiler::Profiler::EndScope(pipelineExtensionsProfile);
    // パイプライン構築: 登録済みの拡張を含めて、このビューのパスを並べる。
    renderer::BuildViewPipeline(pipeline, passCtx, env.viewTargets, env.shared, prepared.pipelineOptions, extensions);
    material_demand_detail::CompleteBindings(passCtx);

    const bool graphExecuted = ExecuteViewGraph(passCtx, out, env, scopes.cpuTrace);
    // 後始末: パスの取り込み・描画状態の確定・診断ビューの公開を行う。
    scopes.postTimeline.emplace(profiler::frame_timeline::Event::POST_CLEANUP);
    scopes.cpuTrace.SetPhase(cpu_trace::Phase::POST_CLEANUP);

    renderer::FinishViewPassCapture(call.renderer, env.viewTargets, call.options.capture);
    assert(graphExecuted);
    (void)graphExecuted;
    renderer::CommitViewRenderState(out, env.viewTargets, graphExecuted);

    renderer::PublishRenderDebugView(passCtx, out, call.renderer, env.viewTargets, graphExecuted);
    scopes.cleanupProfile.emplace(profiler::ProfilerMarker("RenderSystem::Cleanup", "Rendering"));
}

/// @brief パス文脈を組み立て、スキニング・抽出・環境の準備を行ってから、パイプラインを実行する。
void RenderViewPasses(const ViewEnv& env, ViewPrepared& prepared, ViewScopes& scopes)
{
    const ViewCall& call = env.call;
    const auto outputRT = call.target.outputRT;
    PrepareViewPassResources(env, prepared);
    const auto passContextProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::PassContextSetup", "Rendering"));
    renderer::OcclusionCuller occlusionCuller;

    // パス文脈の組み立て: 視錐台・カリング設定・診断表示・UI 設定を 1 つの文脈へ集める。
    // 以降の抽出とパスは、この文脈の値だけを読む。
    RenderViewInputs passCtx{
        call.scene, {call.renderer, call.resources, env.camera, env.rs,
        outputRT, call.target.cullingMask
    }};
    // Textures().Load が IBL テクスチャをキャッシュするため、ビューごとの参照解決で再読込しない。
    // IBL のテクスチャはビューごとの環境の状態 (passCtx) が持つので、文脈を組んだ直後に解決する。
    render_view_detail::ResolveViewIblTextures(call.resources, env.rs, passCtx);
    // このビュー 1 回の実行結果 (統計・スキニングの受領票・静的影キャッシュの結果)。パスの入力 (passCtx) とは分けて持つ。
    renderer::RenderPassOutputs out;
    InitPassContextFrame(passCtx, env, env.culling.frustumCulling);
    // パッチ選択の借用期間中は値渡しの所有者が生存し、所有者がなければビュー内で選択する。
    renderer::SurfacePatchSelectionCacheOwner localSurfacePatchPlans;
    renderer::SurfacePatchSelectionCache surfacePatchExecutionCache;
    const auto& surfacePatchPlans = call.options.surfacePatchPlans;
    const auto surfacePatchLease = (surfacePatchPlans ? *surfacePatchPlans : localSurfacePatchPlans).Borrow(
        {call.resources.GetInstanceId(), call.resources.Lifetime().CurrentEpoch(), call.scene.GetRenderSceneGeneration(),
         env.viewKey, outputRT.id, outputRT.gen}, surfacePatchExecutionCache);
    passCtx.surfacePatchSelectionCache = &surfacePatchExecutionCache;
    // 拡張が通常経路 (スキニングの省略・プローブ捕捉の予算) へ求める値は、設定と許可がそろったこの時点で決める。
    passCtx.extensionDemands = renderer::CollectExtensionDemands(env.extensionSnapshot.graphics, passCtx);
    FinishPassContext(passCtx, env, prepared, env.culling);
    const auto screenEffects = renderer::PrepareScreenSpaceViewEffects(passCtx, env.viewTargets,
        HasInstanceErasePreview(call.options.ui), call.frameCount);
    LogObjectMaskState(passCtx.objectMaskEnabled ? "(enabled)" : screenEffects.objectMaskDisabledReason,
        env.rs, call.target.settings, env.viewKey);

    SubmitViewLighting(passCtx, env, prepared, occlusionCuller);
    profiler::Profiler::EndScope(passContextProfile);

    // 抽出段 (3/3): スキニング、水の要求、Scene からの描画入力の抽出を順に行う。
    // プローブも同じ入力を読むため、グラフ外の捕捉より前に変形と抽出を完了する。
    scopes.cpuTrace.SetPhase(cpu_trace::Phase::SKIN);
    skinning_demand_detail::GpuOutputDemandScope gpuOutputDemand(passCtx, out, call.renderer);
    RunSkinningCompute(passCtx, out, call.renderer);
    RequestWaterfallFluidForView(call.scene, env.camera, *passCtx.cullingView.frustum, passCtx.height);
    scopes.cpuTrace.SetPhase(cpu_trace::Phase::EXTRACT);
    auto* reusableGeometry = render_extraction_detail::ResolveSharedFrameGeometry(call.scene, call.options.frameGeometry);
    material_demand_detail::BindingDemandScope materialDemand(passCtx);
    {
        profiler::frame_timeline::Scope timelineExtract(profiler::frame_timeline::Event::EXTRACT);
        PrepareViewRenderInputs(passCtx, out, reusableGeometry);
    }
    if (passCtx.directionalShadowBakeEnabled) {
        PrepareDirectionalShadowBakeForRender(passCtx, prepared.lighting.dirShadowBakeLight,
            prepared.shadowPreparation.bounds, prepared.lightDir, prepared.lighting.dirShadowBias,
            prepared.shadowPreparation.shadows);
    }
    scopes.cpuTrace.SetPhase(cpu_trace::Phase::ENVIRONMENT_PIPELINE);

    // 環境の準備: IBL・AO・コンタクトシャドウの強度を抽出済みの入力から確定する。
    render_view_detail::PrepareViewEnvironment(passCtx, env.viewTargets, env.iblSource,
        screenEffects.ambientOcclusionStrength, screenEffects.contactShadowStrength);
    ExecuteViewPipeline(passCtx, out, env, prepared, scopes);
}

}

void RenderSystem(Scene& scene,
                  renderer::IRenderer& renderer,
                  renderer::ResourceManager& resources,
                  const renderer::Camera& inputCamera,
                  const RenderViewTarget& view,
                  const RenderSystemOptions& options)
{
    FBZZ_PROFILE_SCOPE("RenderSystem");
    // フレーム時間は呼び出しの先頭で Time から 1 度だけ写す。以降の抽出・パスは文脈の値だけを読む。
    const ViewCall call{scene, renderer, resources, view, options,
        Time::frameCount, Time::time, Time::deltaTime, Time::unscaledDeltaTime};
    // 同期段。描画抽出・診断パスが読む材質・粒子・診断用コライダーを、抽出より前に 1 回だけ揃える (抽出とパスは同期しない)。
    SyncRenderSceneState(scene, options.debugView ? *options.debugView : DebugViewSettings{});
    const uint32_t viewKey = ResolveViewKey(options.ui, view.settings);
    ViewScopes scopes(call, viewKey);
    const auto viewSettingsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ResolveViewSettings", "Rendering"));

    // 呼び出し側で指定しなければ、Standalone でもシーンのメインカメラの設定を使う。
    const CameraCullingSettings resolvedCulling =
        options.culling ? *options.culling : ResolveGameCullingSettings(scene);
    const auto viewSettings = render_view_detail::ResolveViewSettings(scene, inputCamera, view.settings);
    profiler::Profiler::EndScope(viewSettingsProfile);

    const bool experimentalFeaturesEnabled = core::DeveloperMode::IsEnabled();
    // 計画の解決と構築が同じ拡張の一覧を見るよう、呼び出しの先頭で 1 度だけ写しを借りる。
    const auto extensionSnapshot = RenderExtensionRegistry::Instance().Acquire();

    // UI の通知は Script 後に確定する。描画資源の初期化失敗でも CPU 入力を止めない。
    UpdateViewUiInteraction(call, viewSettings.camera);

    const auto sharedResourcesProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::SharedResourceSetup", "Rendering"));
    auto& renderResources = resources.Lifetime().AcquireOwnedSystem<renderer::RenderResources>();
    renderResources.SetExperimentalFeaturesEnabled(experimentalFeaturesEnabled);
    ReleaseCachesOnNewFrame(resources, renderResources, viewSettings.settings);
    scopes.cpuTrace.SetViewId(viewKey);
    auto& viewTargets = renderResources.View(viewKey);
    profiler::Profiler::EndScope(sharedResourcesProfile);
    // 共通資源 (定数バッファ・既定の PSO・拡張の共有状態) の持ち主。機能ごとの持ち主は各パスが自分で引く。
    auto& shared = resources.Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>();

    // ビューの準備 (1/3): スキニング用の資源をそろえ、ライトと影の入力を解決する。
    // 資源が用意できなければ、ここでこのビューの描画を打ち切る。
    PrepareViewSkinning(scene, renderer, resources);
    const ViewEnv env{call, viewSettings.camera, viewSettings.settings, renderResources, viewTargets, shared,
        *extensionSnapshot, resolvedCulling, viewSettings.iblSource, experimentalFeaturesEnabled, viewKey};
    ViewPrepared prepared;
    if (!PrepareViewStage(env, prepared)) {
        return;
    }
    // 同じビューを Edit と Play が順に使う。既存の退避先を借りただけなら Play 停止時に返さない。
    const auto previousRefraction = viewTargets.particleSceneColorRT.Handle();
    RenderViewPasses(env, prepared, scopes);
    resources.Lifetime().AcquireOwnedSystem<ScenePassResourceOwner>().RecordView(
        scene.GetRenderSceneGeneration(), viewKey, previousRefraction, viewTargets.particleSceneColorRT.Handle());
}

}
