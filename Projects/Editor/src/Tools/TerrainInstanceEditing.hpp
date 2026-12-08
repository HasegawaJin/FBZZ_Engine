/// @file    TerrainInstanceEditing.hpp
/// @brief   配置の個体編集・再接地・密度調整を同じ保存履歴へ確定する。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#pragma once
#include "TerrainScatter.hpp"
#include <Editor/Op/EditorOperator.hpp>
namespace fbzz::editor {
struct TerrainInstanceEdit {
    std::string owner, definition, provenance, newName; ///< 編集対象の所有者、定義アセット、由来、新規作成時の名前。
    std::vector<renderer::InstancePlacement> placements; ///< 編集後の配置。
};
/// @brief 地形の配置インスタンスの編集をまとめて Undo 可能な 1 操作として確定する。
/// @param[in,out] context エディターコンテキスト。アクティブシーンと Undo 履歴を更新する。
/// @param[in] edits 所有者ごとの編集。
/// @param[in] affected 結果のメッセージに載せる、編集した配置の数。
/// @return シーンが無い、配置先が変わった、素材を解決できない場合はエラー。エラー時はシーンを変更しない。ディスクへは保存時に確定する。
[[nodiscard]] OpResult CommitTerrainInstanceEdits(EditorContext& context, std::vector<TerrainInstanceEdit> edits, size_t affected);
/// @brief 行列を配置の位置・回転・スケールへ分解する。
/// @param[in] matrix 分解するワールド行列。直交する 3 軸で、各軸の長さが 0 でないこと。
/// @param[out] placement 位置・オイラー角 [rad]・スケールを書き込む。失敗時は未変更。
/// @return 非有限値・ほぼ 0 のスケール・非直交の軸なら false。
[[nodiscard]] bool DecomposeTerrainPlacement(const math::Matrix4& matrix, renderer::InstancePlacement& placement);
/// @brief 地形の配置インスタンスを編集する Op を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterTerrainInstanceEditingOperators(OperatorRegistry& registry);
} // namespace fbzz::editor
