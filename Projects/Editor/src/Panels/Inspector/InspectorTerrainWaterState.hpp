/// @file    InspectorTerrainWaterState.hpp
/// @brief   Terrain / Water Inspector が描画をまたいで持つ UI 状態。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Editor/Op/EditorOperator.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <cstdint>
#include <memory>
#include <string>

namespace fbzz::editor {

class UndoStack;

/// Nature Rules (Relief / River / Seam) の検査フォームと直近の結果。
struct NatureInspectionState {
    std::uint64_t sceneGeneration = 0; ///< 検査対象を選んだ時点の RenderScene 世代。変わったら破棄する。
    std::string   node;                ///< 検査対象ノードの GUID。
    std::string   target;              ///< 接続先 (River の出口・Seam の隣接地形) の GUID。
    OpArgs        args;                ///< 検査 Operator へ渡す引数。
    OpResult      lastResult;          ///< 直近の検査結果。
    bool          inspected = false;   ///< lastResult が現在の引数に対する結果か。
};

/// Terrain 配列編集を 1 Undo にまとめるための、最初の変更直前のスナップショット。
struct TerrainInspectorEditState {
    scene::Scene*   scene = nullptr;        ///< 編集中のシーン。
    std::uint64_t   sceneGeneration = 0;    ///< 編集開始時の RenderScene 世代。
    scene::EntityID id;                     ///< 編集中の Terrain を持つ GameObject。
    std::uint64_t   lifetime = 0;           ///< 編集開始時の Terrain コンポーネント寿命。
    UndoStack*      undo = nullptr;         ///< 編集開始時の Undo 履歴。
    std::uint32_t   activeId = 0;           ///< 編集中の ImGui 項目 ID (ImGuiID)。
    std::unique_ptr<scene::TerrainComponent> before; ///< 編集開始前の Terrain。
};

/// Terrain / Water Inspector の UI 状態。InspectorPanel が所有する。
struct TerrainWaterInspectorState {
    NatureInspectionState relief;           ///< Terrain Relief Rules の検査状態。
    NatureInspectionState river;            ///< River Nature Rules の検査状態。
    NatureInspectionState seam;             ///< Terrain Seam Rules の検査状態。
    TerrainInspectorEditState terrainEdit;  ///< Terrain の連続編集の Undo 追跡。
    int terrainPendingCols = -1;            ///< Terrain の列数をドラッグ中の仮値。未編集は -1。
    int terrainPendingRows = -1;            ///< Terrain の行数をドラッグ中の仮値。未編集は -1。
    int gridPendingCols = -1;               ///< Terrain Grid の既定列数をドラッグ中の仮値。未編集は -1。
    int gridPendingRows = -1;               ///< Terrain Grid の既定行数をドラッグ中の仮値。未編集は -1。
};

} // namespace fbzz::editor
