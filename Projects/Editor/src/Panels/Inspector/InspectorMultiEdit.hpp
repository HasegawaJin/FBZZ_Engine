/// @file    InspectorMultiEdit.hpp
/// @brief   複数選択時の Inspector (Transform 一括編集 + 共通コンポーネントの一括編集)。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once
#include <Engine/Scene/Scene.hpp>
#include <any>
#include <array>
#include <cstdint>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <vector>

namespace fbzz::editor {

struct EditorContext;

/// Transform 一括編集の方式。
enum class TransformEditMode { Set, Offset };

/// 共通コンポーネント 1 型ぶんの、ドラッグ 1 回を 1 コマンドにまとめる編集状態。
template<typename T>
struct MultiBulkEdit {
    std::vector<std::string> guids;     ///< 編集対象 GameObject の GUID。
    std::vector<T>           before;    ///< 編集開始時の値。
    std::uint32_t            activeId = 0;      ///< 編集中の ImGui ウィジェット ID (ImGuiID)。
    bool                     active   = false;  ///< 編集が進行中か。
};

/// 複数選択 Inspector の UI 状態。InspectorPanel が所有し、パネルを作り直すと初期化される。
struct MultiSelectInspectorState {
    /// Set モードの軸ごとの編集状態。
    struct AxisEdit {
        const scene::Scene* scene = nullptr;       ///< 編集が属するシーン。切り替わったら破棄する。
        std::vector<std::string> guids;            ///< 編集対象の GUID。
        std::vector<scene::Transform> before;      ///< 編集開始時の Transform。
        std::vector<scene::Transform> after;       ///< 編集後の Transform。
    };

    std::uint64_t managedSelectionScene = 0;                                  ///< C# 設定の選択キャッシュが対応する RenderScene 世代。
    std::unordered_map<std::string, std::string> managedSelectedScripts;      ///< 型名ごとに選んだ保存済みスクリプト ID。
    TransformEditMode mode = TransformEditMode::Set;                          ///< Transform 一括編集の現在の方式。
    std::array<AxisEdit, 3> axisEdits;                                        ///< Position / Rotation / Scale の Set モード編集状態。
    float moveDelta[3] = { 0.0f, 0.0f, 0.0f };                                ///< Offset モードの移動量入力。
    float rotDelta[3]  = { 0.0f, 0.0f, 0.0f };                                ///< Offset モードの回転量入力。
    float scaleMul[3]  = { 1.0f, 1.0f, 1.0f };                                ///< Offset モードの拡大率入力。
    char addComponentFilter[64] = {};                                         ///< コンポーネント追加メニューの検索欄。
    std::unordered_map<std::type_index, std::any> bulkEdits;                  ///< 型ごとの MultiBulkEdit。

    /// コンポーネント型 T の一括編集状態を返す。未作成なら初期状態で作る。
    template<typename T>
    MultiBulkEdit<T>& BulkEditFor()
    {
        std::any& slot = bulkEdits[std::type_index(typeid(T))];
        if (!slot.has_value()) {
            slot = MultiBulkEdit<T>{};
        }
        return *std::any_cast<MultiBulkEdit<T>>(&slot);
    }
};

/// 複数の GameObject が選択されているときの Inspector 本体を描画する。
/// ids の先頭がプライマリ (値の表示基準)。
/// @param[in,out] state 呼び出し元パネルが所有する UI 状態。
void DrawMultiSelectInspector(EditorContext& ctx, MultiSelectInspectorState& state, const std::vector<scene::EntityID>& ids);

} // namespace fbzz::editor
