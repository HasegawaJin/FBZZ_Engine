/// @file    TerrainSnapshotCommand.hpp
/// @brief   TerrainComponent の編集前後のスナップショットを Undo / Redo へ載せるコマンド。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <memory>
#include <string>

namespace fbzz::editor {

struct EditorContext;
class ICommand;

/// @brief 地形 1 枚の編集前後の値を丸ごと保持し、Undo / Redo で検査つきに差し替えるコマンドを作る。
/// @param[in,out] context 現在のシーンと保存済みマークの通知先。コマンドより長く生きること。
/// @param[in]     nodeId  対象 GameObject の instanceId。
/// @param[in]     before  編集前の値。
/// @param[in]     after   編集後の値。呼び出し時点で地形が持っている値と一致していること。
/// @param[in]     label   履歴に表示する名前。
/// @param[in]     geometry false なら塗りだけを差し替え、形状と物理を再構築しない。
/// @return シーンの世代・コンポーネントの寿命・現在値が期待と違うとき、実行を拒否して理由を返すコマンド。
[[nodiscard]] std::unique_ptr<ICommand> MakeTerrainSnapshotCommand(
    EditorContext& context, std::string nodeId, scene::TerrainComponent before, scene::TerrainComponent after,
    std::string label = "Resize Terrain", bool geometry = true);

} // namespace fbzz::editor
