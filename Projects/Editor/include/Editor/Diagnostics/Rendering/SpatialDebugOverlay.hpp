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

namespace fbzz::scene {
class Scene;
struct ScriptDebugDrawCommand;
struct PhysicsSpatialDebugSnapshot;
}
namespace fbzz::editor {
struct EditorContext;

/// @brief スナップショットが今のシーンと要求に対するものかを照合する値。
struct SpatialDebugOverlayContext {
    uint64_t sceneGeneration = 0; ///< 表示中のシーンの世代。0 は照合できない。
    uint64_t expectedRevision = 0; ///< 最後に出した収集要求の版。0 は照合できない。
};

/// @brief 描画コマンドへの変換結果。
struct SpatialDebugOverlayResult {
    bool snapshotAccepted = false; ///< スナップショットを採用したか。
    std::size_t drawCommands = 0; ///< 追加した描画コマンド数。
    std::string status; ///< 収集状態の表示文字列。
};

/// @brief 検証済みのスナップショットの値を追記する。生成元やシーンの所有物は保持しない。
/// @note コマンド数は設定で、出力全体は 8192 件で上限を掛ける。
SpatialDebugOverlayResult BuildPhysicsSpatialDebugCommands(const scene::PhysicsSpatialDebugSnapshot& snapshot,
    const SpatialDebugSettings& settings, const SpatialDebugOverlayContext& context,
    std::vector<scene::ScriptDebugDrawCommand>& commands);

/// @brief 現在の設定と選択から、物理側へ収集要求を出す。シーンか実行状態が変われば前の公開物を捨てる。
void UpdateSpatialDebugRequests(EditorContext& ctx, scene::Scene* activeScene, bool runtimeActive);
/// @brief 最後に公開されたスナップショットから、Scene View へ描くコマンド列を作り直す。
void BuildSpatialDebugOverlay(EditorContext& ctx, const scene::Scene& activeScene,
    std::vector<scene::ScriptDebugDrawCommand>& commands);
/// @brief Stop と Shutdown で、公開物をただちに失効させる。
void ResetSpatialDebugCapture();

} // namespace fbzz::editor
