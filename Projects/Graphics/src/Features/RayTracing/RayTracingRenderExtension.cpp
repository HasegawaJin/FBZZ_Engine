/// @file    RayTracingRenderExtension.cpp
/// @brief   RayTracing / PathTracing の準備・計画値・パスの挿入を IRenderExtension として実装する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/RayTracing/RayTracingRenderExtension.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Features/RayTracing/RayRenderPlanResolver.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionId.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/RayTracing/RayDebugPipeline.hpp>
#include <Graphics/Features/RayTracing/RayViewParts.hpp>
#include <Graphics/Features/RayTracing/PathTracing/PathTracingPipeline.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionPipeline.hpp>
#include <Graphics/Frame/Passes/PartReader.hpp>
#include "../Pipeline/View/ViewTransients.hpp"
#include <Graphics/Frame/View/RenderMode.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {
namespace {

/// @brief RT・PathTracing をビューへ差し込む拡張。
/// @note 準備の結果 (診断・反射・パスが使えるか) は 1 回のビュー構築の間だけ m_build に持つ。
class RayTracingRenderExtension final : public IRenderExtension {
public:
    [[nodiscard]] std::string_view Name() const override { return RAY_TRACING_EXTENSION_ID; }

    void BeginViewBuild(RenderViewInputs& context) override
    {
        context.dedicatedViewActive = false;
        m_build = {};
    }

    void ContributeDemands(const RenderViewInputs& context, RenderExtensionDemands& demands) const override
    {
        const auto rayDemands = RayTracingExtensionDemands(context.experimentalFeaturesEnabled, context.settings);
        demands.keepsAllSkinningOutputs = demands.keepsAllSkinningOutputs || rayDemands.keepsAllSkinningOutputs;
        demands.boundsProbeCapture = demands.boundsProbeCapture || rayDemands.boundsProbeCapture;
    }

    void RegisterStates(RenderViewResources& view, CommonRenderResources& shared) override
    {
        RegisterRayTracingView(view);
        RegisterRayTracingShared(shared);
    }

    void PrepareView(RenderViewInputs& context, RenderViewResources& view, CommonRenderResources& shared) override
    {
        // 効果の計画が読む部品と、シーン単位の持ち主 (加速構造と表) を、入力全体から 1 回だけ取り出す。
        const RayViewParts parts{PartReader{context}};
        auto& rayScene = context.resources.Lifetime().AcquireOwnedSystem<RayTracingScene>();
        // フレームの準備の段: フレームが変わったら前フレームの準備結果を捨て、古い AS と表を退役させる。
        // 効果を描かないフレームでも、実験機能が許可されていれば退役だけは進める。
        if (context.experimentalFeaturesEnabled) {
            rayScene.BeginFrame(RaySceneDevice{parts.core});
        }
        // 各効果は、フレーム × 対象集合ごとに 1 回だけ作られる集合と TLAS を受け取る (同じフレームの別のビューは同じものを読む)。
        m_build.debugReady = PrepareRayDebugView(parts.core, parts.plan, rayScene, view, shared);
        m_build.reflectionReady = PrepareRayReflectionView(parts, rayScene, context, view, shared, view.renderPlan.rasterPlan);
        m_build.pathReady = PrepareRayPathView(parts, rayScene, view, shared);
    }

    [[nodiscard]] bool ResolveRenderMode(const RenderPlanInputs& inputs, const RenderModeRequest& request,
        const RenderAvailability& available, ResolvedRenderPlan& plan) const override
    {
        // レイ追跡の準備状況と被覆は、自分がビュー・共有へ預けた状態から決める。
        RayTracingAvailability rayAvailability;
        SceneRayCoverage coverage;
        rayAvailability.experimentalFeaturesEnabled = inputs.experimentalFeaturesEnabled;
        FillRayTracingAvailability(inputs, available, m_build.reflectionReady, rayAvailability, coverage);
        ResolveRayTracingRenderPlan({request, inputs.capabilities, coverage, rayAvailability, available}, plan);
        return true;
    }

    void PlanView(RenderViewInputs& context, RenderViewResources& view, const ResolvedRenderPlan& plan) override
    {
        const auto& settings = context.settings;

        // レイ反射が縮退した場合も、Deferred 表面で使える SSR と IBL は残す。
        context.specularProvider = m_build.reflectionReady && plan.reflection.enabled ? SpecularProvider::RAY_TRACED : SpecularProvider::RASTER;
        context.externalReflectionResolvePlanned = context.experimentalFeaturesEnabled
            && settings.modeRequest.mode == RenderMode::HYBRID && plan.rasterPlan.UsesDeferredLighting()
            && !settings.IsUnlit() && !settings.IsWireframe() && !IsRayDebugView(settings.plan.viewMode);
        if (context.specularProvider != SpecularProvider::RAY_TRACED) {
            auto& rayView = RayTracingView(view);
            rayView.reflection.reconstruction.historyValid = false;
            rayView.reflection.reconstruction.prepared = false;
            context.externalReflectionReconstructionPrepared = false;
        }
    }

    [[nodiscard]] bool BuildWholeView(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
        CommonRenderResources& shared, const ViewPipelineExtensions& extensions) override
    {
        if (m_build.pathReady && view.renderPlan.effectiveMode == RenderMode::PATH_TRACING) {
            // パストレースの専用ビューを組む。中間資源 (HDR・ブルームなど) の申告は、通常経路と同じ関数を使う。
            const RayViewParts parts{PartReader{context}};
            const bool upscale = BeginRayPathView(pipeline, parts, context, context, view, extensions);
            view_pipeline_detail::DeclareViewTransients(pipeline, context, view, false);
            BuildRayPathViewPipeline(pipeline, parts, view, shared, extensions, upscale);
            return true;
        }

        // 通常経路で組むビューには、パストレーシングの履歴を持ち越さない。
        RayTracingView(view).path.history.Reset();
        return false;
    }

    void AddAfterGBufferPasses(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
        CommonRenderResources& shared) override
    {
        if (context.specularProvider == SpecularProvider::RAY_TRACED) {
            BuildRayReflectionPipeline(pipeline, RayViewParts{PartReader{context}}, context, view, shared);
        }
    }

    void AddPresentationDiagnostics(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
        CommonRenderResources& shared, GraphTargetId source) override
    {
        if (m_build.debugReady) {
            BuildRayDebugPipeline(pipeline, view, shared, context.resources, source);
        }
    }

private:
    /// @brief レイ反射のパイプラインに必要な資源がそろい、今回の構築で反射の準備に成功したかを返す。
    /// @param[in] inputs 資源・ハンドル。
    /// @param[in] reflectionPrepared PrepareRayReflectionView が今回の構築で true を返したか。
    /// @param[in] rayView レイ追跡のビュー別の状態。
    /// @param[in] rayShared レイ追跡の共有状態。
    /// @return 反射を実行できる状態なら true。
    static bool IsReflectionPipelineReady(const RenderPlanInputs& inputs, bool reflectionPrepared,
        const RayTracingViewState& rayView, const RayTracingSharedState& rayShared)
    {
        auto& resources = inputs.resources;
        const auto& reflection = rayView.reflection;
        return reflection.gpu.ready
            && resources.Get(reflection.output) && resources.Get(reflection.constants)
            && resources.Get(rayShared.reflectionShader) && reflectionPrepared;
    }

    /// @brief パストレーシングのパイプラインに必要な資源・シェーダー・ラスタ経路がそろっているかを返す。
    /// @param[in] inputs 資源・ビュー・共有資源。
    /// @param[in] base 通常経路が埋めた準備状況。
    /// @param[in] rayView レイ追跡のビュー別の状態。
    /// @param[in] rayShared レイ追跡の共有状態。
    /// @return パスを実行できる状態なら true。Game の追加条件は含まない。
    static bool IsPathPipelineReady(const RenderPlanInputs& inputs, const RenderAvailability& base,
        const RayTracingViewState& rayView, const RayTracingSharedState& rayShared)
    {
        auto& resources = inputs.resources;
        const auto& view = inputs.view;
        const auto& path = rayView.path;
        // HDR はグラフが確保するので、ビューの内部解像度が決まっているかだけを見る。
        return rayView.pathPrepared && path.gpu.ready && view.width != 0 && view.height != 0
            && resources.Get(path.output) && resources.Get(path.firstSurface)
            && resources.Get(path.firstMaterial) && resources.Get(path.firstGeometry)
            && resources.Get(path.historyBuffer) && resources.Get(path.idsBuffer) && resources.Get(path.constants)
            && resources.Get(rayShared.pathShader) && resources.Get(rayShared.pathResolveShader)
            && resources.Get(rayShared.pathResolvePSO) && resources.Get(inputs.shared.copyColorShader)
            && base.rasterPipelineReady;
    }

    /// @brief 自分の状態 (ビュー・共有の拡張状態) から、レイ追跡の準備状況と被覆を埋める。
    /// @param[in] inputs 資源・設定・ビュー・共有資源・パスのハンドル。
    /// @param[in] base 通常経路が埋めた準備状況。ラスタ経路・深度法線の準備を読む。
    /// @param[in] reflectionPrepared PrepareRayReflectionView が今回の構築で true を返したか。
    /// @param[out] available レイ追跡の準備状況。一度も準備していないビューは未準備のまま。
    /// @param[out] coverage シーンの被覆。一度も準備していないビューは空のまま。
    static void FillRayTracingAvailability(const RenderPlanInputs& inputs, const RenderAvailability& base,
        bool reflectionPrepared, RayTracingAvailability& available, SceneRayCoverage& coverage)
    {
        // 一度も準備していないビューは、レイ追跡の資源が無いので既定の「未準備」のままにする。
        const auto* rayView = FindRayTracingView(inputs.view);
        const auto* rayShared = FindRayTracingShared(inputs.shared);
        if (!rayView || !rayShared) {
            return;
        }
        auto& resources = inputs.resources;
        const auto& reflection = rayView->reflection;
        const auto& path = rayView->path;

        coverage.reflection = rayView->reflectionCovered;
        coverage.path = rayView->pathCovered;
        available.raySceneReady = reflection.gpu.ready || path.gpu.ready;
        available.reflectionPipelineReady = IsReflectionPipelineReady(inputs, reflectionPrepared, *rayView, *rayShared);
        available.pathPipelineReady = IsPathPipelineReady(inputs, base, *rayView, *rayShared);
        const bool gameSurfaceReady = path.game.prepared && base.opaque.depthNormal;
        if (inputs.settings.modeRequest.pathProfile == PathTracingProfile::GAME) {
            available.pathPipelineReady = available.pathPipelineReady && gameSurfaceReady
                && resources.Get(rayShared->gameReconstructionShader);
        }
        available.rasterSurfaceReady = rayView->pathPrepared && gameSurfaceReady;
    }

    /// @brief 1 回のビュー構築の間だけ有効な、準備の結果。
    struct BuildState {
        bool debugReady = false; ///< 診断表示のパスを登録できる状態か。
        bool reflectionReady = false; ///< レイ反射を記録できる状態か。
        bool pathReady = false; ///< パストレーシングを実行できる状態か。
    };

    BuildState m_build; ///< 現在構築中のビューの準備結果。BeginViewBuild で捨てる。
};

} // namespace

RenderExtensionDemands RayTracingExtensionDemands(bool experimentalFeaturesEnabled, const RenderSettings& settings)
{
    RenderExtensionDemands demands;
    if (!experimentalFeaturesEnabled) {
        return demands;
    }

    // RASTER 以外の方式と診断表示は、画面外のスキニング結果もレイが読むので出力を省かない。
    demands.keepsAllSkinningOutputs = settings.modeRequest.mode != RenderMode::RASTER || IsRayDebugView(settings.plan.viewMode);
    // HYBRID は反射プローブの捕捉に加えてレイの描画も走るので、捕捉を予算で絞る。
    demands.boundsProbeCapture = settings.modeRequest.mode == RenderMode::HYBRID;
    return demands;
}

std::shared_ptr<IRenderExtension> MakeRayTracingRenderExtension()
{
    return std::make_shared<RayTracingRenderExtension>();
}

} // namespace fbzz::renderer
