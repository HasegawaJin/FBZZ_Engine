/// @file    RenderViewExtensions.cpp
/// @brief   Scene 側の描画パスとライフサイクルを Graphics に接続する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#include "RenderViewExtensions.hpp"
#include "Debug/DebugPasses.hpp"
#include "Debug/SelectionPasses.hpp"
#include "PostProcess/UIPass.hpp"
#include "../Extraction/RenderSceneMaterialDemand.hpp"
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Rendering/Passes/RenderPipeline.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Renderer/Diagnostics/DebugDraw.hpp>
#include <cassert>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>

namespace fbzz::scene {

namespace {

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

/// @pre パイプラインの実行が終わるまで passCtx と scriptGizmoCapture は有効であること。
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
    for (const auto& description : scene.RenderState().GetUserRenderPasses()) {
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

}

namespace render_view_detail {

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
    extensions.begin = [&scene] { scene.RenderState().ClearUserRenderPasses(); };
    extensions.setup = [&pipeline, &context] { SetupScriptPasses(pipeline, context); };
    extensions.userPasses = [&pipeline, &scene](renderer::UserRenderPassInjectionPoint point) {
        RegisterUserPasses(pipeline, scene, point);
    };
    extensions.depthDebug = [&pipeline, &context, &gizmos] {
        context.scene.RenderState().TickScriptDebugDrawCommands(Time::deltaTime);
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

void AppendUISelectionMaskIfEnabled(RenderPassContext& context)
{
    // 選択輪郭を描かないビューは SelectionMask 自体が走らないため、UI の有効条件だけを見る。
    const auto* ui = context.uiOptions;
    if (context.selectionOutlineEnabled && ui && ui->enabled && ui->context) {
        AppendUISelectionMask(context);
    }
}

void ExecutePreRenderScripts(Scene& scene)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ScriptPreRender");
    ForEachActiveRenderScript(scene, [](Script& script) {
        script.ExecuteProfiledCallback(&Script::OnPreRender, ScriptCallbackKind::PRE_RENDER, "OnPreRender");
    });
}

void ExecutePostRenderScripts(Scene& scene)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ScriptPostRender");
    ForEachActiveRenderScript(scene, [](Script& script) {
        script.ExecuteProfiledCallback(&Script::OnPostRender, ScriptCallbackKind::POST_RENDER, "OnPostRender");
    });
}

}

RenderPipeline::~RenderPipeline()
{
    m_pipeline.BeginBuild();
    m_context.scene.RenderState().ClearUserRenderPasses();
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

}
