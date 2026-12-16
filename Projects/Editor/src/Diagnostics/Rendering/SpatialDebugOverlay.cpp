/// @file    SpatialDebugOverlay.cpp
/// @brief   所有者に依存しないスナップショットの検証と、Scene View の空間描画コマンドの構築。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#include <Editor/Diagnostics/Rendering/SpatialDebugOverlay.hpp>
#include <Editor/EditorContext.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Physics/SpatialDebugSnapshot.hpp>
#include <Engine/Scene/Systems/Physics/PhysicsSystem.hpp>
#include <Physics/Collision/BroadPhase/BroadPhaseDebugSnapshot.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <Engine/Scene/Rendering/ScriptDebugDraw.hpp>

namespace fbzz::editor {
namespace {
constexpr std::size_t MAX_COMMANDS = 8192;
constexpr math::Vector4 STATIC_COLOR{0.25f, 0.65f, 1.0f, 1.0f};
constexpr math::Vector4 DYNAMIC_COLOR{1.0f, 0.65f, 0.2f, 1.0f};
constexpr math::Vector4 UNOBSERVED_COLOR{0.55f, 0.55f, 0.65f, 1.0f};
constexpr math::Vector4 CANDIDATE_COLOR{1.0f, 0.9f, 0.2f, 1.0f};

bool Bounds(const math::Vector3& low, const math::Vector3& high,
    math::Vector3& center, math::Vector3& halfExtents)
{
    if (!math::IsFinite(low) || !math::IsFinite(high) || low.x > high.x || low.y > high.y || low.z > high.z) {
        return false;
    }
    center = low * 0.5f + high * 0.5f;
    halfExtents = high * 0.5f - low * 0.5f;
    return math::IsFinite(center) && math::IsFinite(halfExtents);
}

/// @note この上限つきの出力先は、有効な表示内容すべてで共有する。
struct CommandSink {
    std::vector<scene::ScriptDebugDrawCommand>& commands; ///< 描画コマンドの追加先。所有しない。
    const SpatialDebugSettings& settings; ///< 表示設定。所有しない。
    std::size_t start = commands.size(); ///< 追加を始めた時点の commands の件数。上限と出力数の計算に使う。
    std::size_t invalidBounds = 0; ///< 範囲が不正で描かなかった数。
    bool budgetLimited = false; ///< 上限に達してコマンドを省いたか。

    bool Push(scene::ScriptDebugDrawCommand command)
    {
        if (commands.size() >= MAX_COMMANDS || commands.size() - start
            >= static_cast<std::size_t>(std::clamp(settings.maxDrawCommands, 1, 4096))) {
            budgetLimited = true;
            return false;
        }
        command.depthTest = settings.depthTest;
        commands.push_back(command);
        return true;
    }

    void Box(const math::Vector3& low, const math::Vector3& high, const math::Vector4& color)
    {
        scene::ScriptDebugDrawCommand command;
        command.type = scene::ScriptDebugDrawType::Box;
        command.color = color;
        if (!Bounds(low, high, command.a, command.halfExtents)) {
            ++invalidBounds;
            return;
        }
        (void)Push(command);
    }

    void Pair(const physics::BroadPhaseDebugPair& pair)
    {
        scene::ScriptDebugDrawCommand command;
        command.type = scene::ScriptDebugDrawType::Line;
        command.color = CANDIDATE_COLOR;
        math::Vector3 ignored;
        if (!Bounds(pair.boundsA.min, pair.boundsA.max, command.a, ignored)
            || !Bounds(pair.boundsB.min, pair.boundsB.max, command.b, ignored)) {
            ++invalidBounds;
            return;
        }
        (void)Push(command);
    }

    void Finish(SpatialDebugOverlayResult& result)
    {
        result.drawCommands = commands.size() - start;
        result.status += " | drawn " + std::to_string(result.drawCommands);
        if (budgetLimited) {
            result.status += " | DRAW BUDGET TRUNCATED";
        }
        if (invalidBounds) {
            result.status += " | invalid bounds skipped " + std::to_string(invalidBounds);
        }
    }
};

} // namespace

SpatialDebugOverlayResult BuildPhysicsSpatialDebugCommands(const scene::PhysicsSpatialDebugSnapshot& snapshot,
    const SpatialDebugSettings& settings, const SpatialDebugOverlayContext& context,
    std::vector<scene::ScriptDebugDrawCommand>& commands)
{
    SpatialDebugOverlayResult result;
    if (!settings.AnyCapture()) {
        result.status = "OFF";
        return result;
    }
    if (!context.sceneGeneration || snapshot.sceneGeneration != context.sceneGeneration
        || !context.expectedRevision || snapshot.revision != context.expectedRevision || !snapshot.physics) {
        result.status = "Waiting: scene/request Physics snapshot identity mismatch";
        return result;
    }
    const auto& broadphase = *snapshot.physics;
    if (!broadphase.worldEpoch || !broadphase.sequence || !broadphase.request.enabled) {
        result.status = "Waiting for a completed Physics step";
        return result;
    }
    if (settings.selectedOnly && !broadphase.selectionValid) {
        result.status = broadphase.workLimitReached ? "Selected collider lookup budget reached"
                                                    : "Selected object has no enabled Physics collider";
        return result;
    }
    result.snapshotAccepted = true;
    result.status = "Final substep pre-NarrowPhase/Resolve | step sequence " + std::to_string(broadphase.sequence)
        + " | proxies " + std::to_string(broadphase.totalProxies) + " | candidates " + std::to_string(broadphase.totalPairs);
    CommandSink sink{commands, settings};
    if (settings.CapturesHierarchy()) {
        if (broadphase.structure == physics::BroadPhaseDebugStructure::BVH) {
            for (const auto& node : broadphase.nodes) {
                if (sink.budgetLimited) {
                    break;
                }
                if (node.depth < static_cast<uint32_t>(std::max(0, settings.minDepth))
                    || node.depth > static_cast<uint32_t>(std::max(0, settings.maxDepth))) {
                    continue;
                }
                sink.Box(node.bounds.min, node.bounds.max, UNOBSERVED_COLOR);
            }
        } else if (broadphase.structure == physics::BroadPhaseDebugStructure::BRUTE_FORCE) {
            result.status += " | BVH unavailable: production brute-force broadphase";
        } else if (broadphase.structure == physics::BroadPhaseDebugStructure::EMPTY) {
            result.status += " | broadphase empty";
        } else {
            result.status += " | BVH unavailable";
        }
    }
    if (settings.CapturesProxyBounds()) {
        for (const auto& proxy : broadphase.proxies) {
            if (sink.budgetLimited) {
                break;
            }
            sink.Box(proxy.bounds.min, proxy.bounds.max, proxy.isStatic ? STATIC_COLOR : DYNAMIC_COLOR);
        }
    }
    if (settings.CapturesCandidatePairs()) {
        if (broadphase.candidatePairsAvailable) {
            for (const auto& pair : broadphase.pairs) {
                if (sink.budgetLimited) {
                    break;
                }
                sink.Pair(pair);
            }
        } else {
            result.status += " | candidate pairs unavailable: no observed broadphase pass";
        }
    }
    if (broadphase.nodesTruncated || broadphase.proxiesTruncated || broadphase.pairsTruncated || broadphase.workLimitReached) {
        result.status += " | SNAPSHOT TRUNCATED";
    }
    sink.Finish(result);
    return result;
}

void ResetSpatialDebugCapture()
{
    scene::PhysicsSystem::InvalidateSpatialDebugSnapshot();
}

void UpdateSpatialDebugRequests(EditorContext& ctx, scene::Scene* activeScene, bool runtimeActive)
{
    auto& state = ctx.spatialDebugVisualization;
    const uint64_t generation = activeScene ? activeScene->GetRenderSceneGeneration() : 0;
    if (state.captureSceneGeneration != generation || state.captureRuntimeActive != runtimeActive) {
        ResetSpatialDebugCapture();
        state.captureSceneGeneration = generation;
        state.captureRuntimeActive = runtimeActive;
        state.drawCommands = 0;
    }
    auto& settings = state.settings;
    settings.Clamp();
    scene::PhysicsSpatialDebugRequest request;
    request.sceneGeneration = generation;
    if (activeScene && !ctx.selectedEntities.empty() && activeScene->GetGameObject(ctx.selectedEntities.front())) {
        request.selectedEntity = ctx.selectedEntities.front();
    }
    auto& physics = request.physics;
    physics.enabled = generation && runtimeActive && settings.AnyCapture();
    physics.hierarchy = settings.hierarchy;
    physics.bounds = settings.proxyBounds;
    physics.candidatePairs = settings.candidatePairs;
    physics.selectedOnly = settings.selectedOnly;
    physics.minDepth = static_cast<uint32_t>(settings.minDepth);
    physics.maxDepth = static_cast<uint32_t>(settings.maxDepth);
    const auto budget = static_cast<std::size_t>(settings.maxDrawCommands);
    physics.maxNodes = budget;
    physics.maxProxies = budget;
    physics.maxPairs = budget;
    state.requestRevision = scene::PhysicsSystem::SetSpatialDebugRequest(request);
    if (!physics.enabled) {
        if (!settings.enabled) {
            state.status = "OFF";
        } else {
            state.status = runtimeActive ? "No display contents selected" : "Play to update Physics broadphase";
        }
        state.drawCommands = 0;
    }
}

void BuildSpatialDebugOverlay(EditorContext& ctx, const scene::Scene& activeScene,
    std::vector<scene::ScriptDebugDrawCommand>& commands)
{
    commands.clear();
    auto& state = ctx.spatialDebugVisualization;
    state.drawCommands = 0;
    const SpatialDebugOverlayContext context{activeScene.GetRenderSceneGeneration(), state.requestRevision};
    if (state.captureSceneGeneration != context.sceneGeneration) {
        state.status = "Waiting: scene changed";
        return;
    }
    if (!state.settings.AnyCapture() || !state.captureRuntimeActive) {
        return;
    }
    const auto snapshot = scene::PhysicsSystem::GetSpatialDebugSnapshot(context.sceneGeneration);
    if (!snapshot) {
        state.status = "Waiting for a completed Physics step";
        return;
    }
    const auto result = BuildPhysicsSpatialDebugCommands(*snapshot, state.settings, context, commands);
    state.status = result.status;
    state.drawCommands = result.drawCommands;
}

} // namespace fbzz::editor
