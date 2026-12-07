/// @file    RayTracingRenderExtension.cpp
/// @brief   RayTracing / PathTracing の準備・計画値・パスの挿入を IRenderExtension として実装する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RayTracing/RayTracingRenderExtension.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/RayTracing/RayTracingPipeline.hpp>
#include <Graphics/Renderer/View/RenderMode.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>

namespace fbzz::renderer {
namespace {

/// @brief RT・PathTracing をビューへ差し込む拡張。
/// @note 準備の結果 (診断・反射・パスが使えるか) は 1 回のビュー構築の間だけ m_build に持つ。
class RayTracingRenderExtension final : public IRenderExtension {
public:
    [[nodiscard]] std::string_view Name() const override { return "RayTracing"; }

    void BeginViewBuild(RenderPassContext& context) override
    {
        context.rayPathViewActive = false;
        m_build = {};
    }

    void PrepareView(RenderPassContext& context, RenderViewResources& view, RenderSharedResources& shared) override
    {
        m_build.debugReady = PrepareRayDebugView(context, view, shared);
        m_build.reflectionReady = PrepareRayReflectionView(context, view, shared, view.renderPlan.rasterPlan);
        m_build.pathReady = PrepareRayPathView(context, view, shared);
    }

    void PlanView(RenderPassContext& context, RenderViewResources& view, const ResolvedRenderPlan& plan) override
    {
        const auto& settings = context.settings;

        // レイ反射が縮退した場合も、Deferred 表面で使える SSR と IBL は残す。
        context.rayReflectionPlanned = m_build.reflectionReady && plan.reflection.enabled;
        context.externalReflectionResolvePlanned = context.experimentalRayTracingEnabled
            && settings.modeRequest.mode == RenderMode::HYBRID && plan.rasterPlan.UsesDeferredLighting()
            && !settings.IsUnlit() && !settings.IsWireframe() && !IsRayDebugView(settings.viewMode);
        if (!context.rayReflectionPlanned) {
            view.rayReflection.reconstruction.historyValid = false;
            view.rayReflection.reconstruction.prepared = false;
            context.rayReflectionReconstructionPrepared = false;
        }
    }

    [[nodiscard]] bool BuildWholeView(RenderPipeline& pipeline, RenderPassContext& context, RenderViewResources& view,
        RenderSharedResources& shared, const ViewPipelineExtensions& extensions) override
    {
        if (m_build.pathReady && view.renderPlan.effectiveMode == RenderMode::PATH_TRACING) {
            BuildRayPathViewPipeline(pipeline, context, view, shared, extensions);
            return true;
        }

        // 通常経路で組むビューには、パストレーシングの履歴を持ち越さない。
        view.rayPath.history.Reset();
        return false;
    }

    void AddAfterGBufferPasses(RenderPipeline& pipeline, RenderPassContext& context, RenderViewResources& view,
        RenderSharedResources& shared) override
    {
        if (context.rayReflectionPlanned) {
            BuildRayReflectionPipeline(pipeline, view, shared, context);
        }
    }

    void AddPresentationDiagnostics(RenderPipeline& pipeline, RenderPassContext& context, RenderViewResources& view,
        RenderSharedResources& shared, std::string_view source) override
    {
        if (m_build.debugReady) {
            BuildRayDebugPipeline(pipeline, view, shared, context.resources, source);
        }
    }

private:
    /// @brief 1 回のビュー構築の間だけ有効な、準備の結果。
    struct BuildState {
        bool debugReady = false; ///< 診断表示のパスを登録できる状態か。
        bool reflectionReady = false; ///< レイ反射を記録できる状態か。
        bool pathReady = false; ///< パストレーシングを実行できる状態か。
    };

    BuildState m_build; ///< 現在構築中のビューの準備結果。BeginViewBuild で捨てる。
};

} // namespace

std::shared_ptr<IRenderExtension> MakeRayTracingRenderExtension()
{
    return std::make_shared<RayTracingRenderExtension>();
}

} // namespace fbzz::renderer
