/// @file    ScriptDebugDrawPass.cpp
/// @brief   スクリプトの Gizmo と debug.Draw* 要求を記録し、深度あり / なしの層へ分けて描く。
/// @author  Hasegawa Jin
/// @date    2026-09-10
#include "DebugPasses.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Rendering/ScriptDebugDraw.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <vector>
#include <string>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>

namespace fbzz::scene {

namespace {

void DrawQueuedCommand(renderer::DebugDraw& draw, const ScriptDebugDrawCommand& command)
{
    draw.SetDepthTest(command.depthTest);
    switch (command.type) {
    case ScriptDebugDrawType::Line:
    case ScriptDebugDrawType::Ray:
        draw.Line(command.a, command.b, command.color);
        break;
    case ScriptDebugDrawType::Sphere:
        draw.Sphere(command.a, command.radius, command.color);
        break;
    case ScriptDebugDrawType::Box:
        draw.Box(command.a, command.halfExtents, command.color);
        break;
    case ScriptDebugDrawType::OrientedBox:
        draw.Box(command.a, command.halfExtents, command.rotation, command.color);
        break;
    case ScriptDebugDrawType::Arrow:
        draw.Arrow(command.a, command.b, command.radius, command.halfExtents.x, command.color);
        break;
    case ScriptDebugDrawType::Cone:
        draw.Cone(command.a, command.b, command.halfExtents.x, command.radius, command.color);
        break;
    case ScriptDebugDrawType::Capsule:
        draw.Capsule(command.a, command.radius, command.halfExtents.x, command.rotation, command.color);
        break;
    case ScriptDebugDrawType::Circle:
        draw.Circle(command.a, command.b, command.radius, command.color);
        break;
    case ScriptDebugDrawType::Arc:
        draw.Arc(command.a, command.b, command.halfExtents, command.radius, command.angle, command.color);
        break;
    }
    draw.SetDepthTest(false);
}

/// @brief OnDrawGizmos を呼ぶ候補。コールバックを越えて Script の参照を持たないよう、識別子だけを控える。
struct GizmoTarget {
    EntityID entity;        ///< Script を持つ個体。
    std::string entry;      ///< 登録先の識別子。
    std::string instance;   ///< Script インスタンスの識別子。
    bool selected;          ///< デバッグ用に選択中か。
};

/// @brief ギズモを描く Script の候補を集める。ScriptSystem が Update を止める条件に合わせて除く。
std::vector<GizmoTarget> CollectGizmoTargets(const RenderViewInputs& ctx)
{
    Scene& scene = ctx.scene;
    std::vector<GizmoTarget> targets;
    for (const EntityID id : scene.GetEntities<ScriptComponent>()) {
        auto* sc = scene.GetComponent<ScriptComponent>(id);
        auto* go = scene.GetGameObject(id);
        // ScriptSystem が Update を止める条件に合わせる。止まったギズモが残ると生死が読めない。
        if (!sc || !go || !go->activeInHierarchy()) {
            continue;
        }
        const bool selected = IsSelectedForDebug(*go, renderer::ReadPart<renderer::SelectionSettings>(ctx));
        for (const auto& entry : sc->scripts)
            if (entry.script && entry.script->enabled && !entry.m_pendingRemoval) {
                targets.push_back({id, entry.inspectionId, entry.script->InspectionId(), selected});
            }
    }
    return targets;
}

/// @brief 控えた識別子から Script を引き直す。登録先とインスタンスが同じものだけを返す。
/// @param[in] runnable true なら、有効で実行できる Script に限る。
Script* ResolveGizmoScript(Scene& scene, const GizmoTarget& target, bool runnable = true)
{
    GameObject* owner = scene.GetGameObject(target.entity);
    auto* scripts = scene.GetComponent<ScriptComponent>(target.entity);
    if (!owner || !scripts || (runnable && !owner->activeInHierarchy())) {
        return nullptr;
    }
    for (const auto& entry : scripts->scripts) {
        // コールバック前に控えた登録先とインスタンスが、どちらも同じであることを確認する。
        if (entry.inspectionId != target.entry || !entry.script || entry.script->InspectionId() != target.instance) {
            continue;
        }
        if (runnable && (!entry.script->enabled || entry.m_pendingRemoval || entry.script->IsRuntimeFaulted())) {
            continue;
        }

        entry.script->SetContext(&scene, owner);
        return entry.script.get();
    }
    return nullptr;
}

/// @brief 候補ごとに OnDrawGizmos と OnDrawGizmosSelected を呼び、終わったら描画先を外す。
void RunScriptGizmoCallbacks(const RenderViewInputs& ctx)
{
    Scene& scene = ctx.scene;
    const std::vector<GizmoTarget> targets = CollectGizmoTargets(ctx);
    // callback を越えて Script/Entry pointer を保持せず、追加は次描画 snapshot から参加する。
    for (const auto& target : targets) {
        if (Script* script = ResolveGizmoScript(scene, target)) {
            script->gizmo.debugDraw = ctx.debugDraw;
            script->ExecuteProfiledCallback(&Script::OnDrawGizmos, ScriptCallbackKind::DRAW_GIZMOS, "OnDrawGizmos");
        }
        ctx.debugDraw->SetDepthTest(false);
        if (target.selected) {
            if (Script* script = ResolveGizmoScript(scene, target)) {
                script->gizmo.debugDraw = ctx.debugDraw;
                script->ExecuteProfiledCallback(&Script::OnDrawGizmosSelected, ScriptCallbackKind::DRAW_GIZMOS_SELECTED, "OnDrawGizmosSelected");
            }
        }
        ctx.debugDraw->SetDepthTest(false);
        if (Script* script = ResolveGizmoScript(scene, target, false)) {
            script->gizmo.debugDraw = nullptr;
        }
    }
}

} // namespace

void CaptureScriptGizmos(const RenderViewInputs& ctx, renderer::DebugDrawCapture& out)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::ScriptGizmos");
    out.Clear();
    const auto spatialCommands = ctx.uiOptions
        ? ctx.uiOptions->spatialDebugCommands : std::span<const ScriptDebugDrawCommand>{};
    if (!ctx.debugView.showScriptGizmos && spatialCommands.empty()) {
        return;
    }

    ctx.debugDraw->BeginCapture(out);

    if (ctx.debugView.showScriptGizmos) {
        RunScriptGizmoCallbacks(ctx);
    }

    constexpr std::size_t MAX_SPATIAL_COMMANDS = 8192;
    for (const auto& command : spatialCommands.first((std::min)(spatialCommands.size(), MAX_SPATIAL_COMMANDS))) {
        DrawQueuedCommand(*ctx.debugDraw, command);
    }

    ctx.debugDraw->EndCapture();
}

bool ScriptGizmoPass::IsEnabled(const Inputs&) const
{
    return m_layer == renderer::DebugDrawLayer::DepthTested
        ? !(m_capture.depthLines.empty() && m_capture.triangles.empty())
        : !m_capture.overlayLines.empty();
}

void ScriptGizmoPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    // 深度付きは TAA 前の HDR、Overlay は TAA 後の画素中心へ描く。
    const auto& camera = in.core.GetCamera();
    const auto viewProjection = m_layer == renderer::DebugDrawLayer::DepthTested
        ? renderer::MakeJitteredViewProjection(camera, in.core.Layout().taaJitterNdcX, in.core.Layout().taaJitterNdcY)
        : camera.GetGpuViewProjection();
    in.Draw().BeginFrame(in.core.Commands(), in.core.Resources(), viewProjection);
    in.Draw().Replay(m_capture, m_layer);
    in.Draw().Flush();
}

} // namespace fbzz::scene
