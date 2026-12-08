/// @file    SpatialDebugOverlay.hpp
/// @brief   検証済みの不変な空間スナップショットを、上限付きの Scene View 値コマンドへ変換する。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#pragma once
#include <Editor/Diagnostics/Rendering/SpatialDebugVisualization.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::renderer { struct RenderBvhDebugSnapshot; }
namespace fbzz::scene {
class Scene;
struct ScriptDebugDrawCommand;
struct PhysicsSpatialDebugSnapshot;
}
namespace fbzz::editor {
struct EditorContext;

struct SpatialDebugOverlayContext {
    uint64_t sceneGeneration = 0;
    uint64_t currentResourceFrameStamp = 0;
    uint64_t expectedPhysicsRevision = 0;
    uint32_t outputId = 0;
    uint32_t outputGeneration = 0;
    bool shadowQueriesEnabled = true;
};

struct SpatialDebugOverlayResult {
    bool snapshotAccepted = false;
    bool traversalStatusAvailable = false;
    std::size_t drawCommands = 0;
    std::string status;
};

/// @brief 検証済みのスナップショットの値を追記する。生成元やシーンの所有物は保持しない。
/// @note 対象ごとのコマンド数は設定で、出力全体は 8192 件で上限を掛ける。
SpatialDebugOverlayResult BuildRenderBvhDebugCommands(const renderer::RenderBvhDebugSnapshot& snapshot,
    const SpatialDebugTargetSettings& settings, const SpatialDebugOverlayContext& context,
    std::vector<scene::ScriptDebugDrawCommand>& commands);
SpatialDebugOverlayResult BuildPhysicsSpatialDebugCommands(const scene::PhysicsSpatialDebugSnapshot& snapshot,
    const SpatialDebugTargetSettings& settings, const SpatialDebugOverlayContext& context,
    std::vector<scene::ScriptDebugDrawCommand>& commands);

void UpdateSpatialDebugRequests(EditorContext& ctx, scene::Scene* activeScene, bool runtimeActive,
    uint32_t outputId, uint32_t outputGeneration);
void BuildSpatialDebugOverlay(EditorContext& ctx, const scene::Scene& activeScene,
    uint32_t outputId, uint32_t outputGeneration, uint64_t currentResourceFrameStamp,
    std::vector<scene::ScriptDebugDrawCommand>& commands, bool shadowQueriesEnabled = true);
/// @brief Stop と Shutdown で、2 つの公開物をただちに失効させる。
void ResetSpatialDebugCapture();

} // namespace fbzz::editor
