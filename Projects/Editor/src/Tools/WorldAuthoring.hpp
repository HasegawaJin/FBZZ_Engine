/// @file    WorldAuthoring.hpp
/// @brief   ワールド UI と AI の操作が共有する、検証付きのオーサリング処理。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Editor/Op/EditorOperator.hpp>
#include <Engine/Scene/World/WorldCell.hpp>
#include <span>

namespace fbzz::scene {
class GameObject;
struct TerrainComponent;
struct TerrainHeightRegion;
}

namespace fbzz::editor {
/// @brief 地形の変更が PCG の標本取りに影響する範囲を、ワールド XZ の保守的な範囲として追加する。
/// @note 引数は順に、地形を持つオブジェクト、変更前の地形、変更後の地形、範囲の追加先。
/// @note 寸法・素材・有効状態が変わったときは前後の全域を、そうでなければ高さ・スプラット・穴の差分だけを追加する。
void CollectTerrainPcgBounds(const scene::GameObject&, const scene::TerrainComponent& before,
    const scene::TerrainComponent& after, std::vector<scene::WorldCellBounds>&);
/// @brief 高さの変更範囲が PCG の標本取りに影響する範囲を、ワールド XZ の保守的な範囲として追加する。
/// @note 引数は順に、地形を持つオブジェクト、地形、変更した高さの範囲、範囲の追加先。
void CollectTerrainPcgBounds(const scene::GameObject&, const scene::TerrainComponent&,
    const scene::TerrainHeightRegion&, std::vector<scene::WorldCellBounds>&);
/// @brief 地形の編集に合わせて PCG の生成物を作り直し、地形のコマンドと 1 つの Undo にまとめる。
/// @note 引数は順に、Op の文脈、影響を受けるワールド XZ の範囲、地形の編集コマンド。地形の編集は適用済みで、生成物の下書きは地形の検証済み履歴を共有する。
/// @note 範囲が空・Undo 記録が無効・編集できない状態・再生成する PCG ボリュームが無いときは、渡した地形のコマンドをそのまま返す。
[[nodiscard]] std::unique_ptr<ICommand> RefreshTerrainPcg(OpContext&, std::span<const scene::WorldCellBounds>,
    std::unique_ptr<ICommand> terrainCommand);
/// @brief ワールドセルの構成を調べる。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult InspectWorldCells(OpContext&, const OpArgs&);
/// @brief ワールドセルの設定を変更する。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult ConfigureWorldCells(OpContext&, const OpArgs&);
/// @brief PCG プロファイルの内容を調べる。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult InspectWorldPcgProfile(OpContext&, const OpArgs&);
/// @brief PCG プロファイルを保存する。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult SaveWorldPcgProfile(OpContext&, const OpArgs&);
/// @brief PCG ボリュームの設定を変更する。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult ConfigureWorldPcgVolume(OpContext&, const OpArgs&);
/// @brief PCG ボリュームの設定と生成状態を調べる。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult InspectWorldPcgVolume(OpContext&, const OpArgs&);
/// @brief 2 つの PCG プロファイルの参照が同じファイルを指すか比べる。
/// @note プロジェクト相対パスと GUID 参照を解決して比べる。新規プロファイルの下書きの保存先も含む。
[[nodiscard]] bool SameWorldPcgProfile(EditorContext&, const std::string& first, const std::string& second);
/// @brief PCG の生成結果を、適用せずにプレビューする。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult PreviewWorldPcg(OpContext&, const OpArgs&);
/// @brief PCG の生成結果をシーンへ適用する。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult GenerateWorldPcg(OpContext&, const OpArgs&);
/// @brief PCG の生成物から生成元の記録を外し、再生成の対象から切り離す。Undo できる。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。生成物でないノードは変更なしで成功する。
[[nodiscard]] OpResult DetachWorldPcg(OpContext&, const OpArgs&);
/// @brief ワールドセルを焼き込む。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult BakeWorldCells(OpContext&, const OpArgs&);
/// @brief ワールドセルの HLOD を作る。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult BuildWorldHlod(OpContext&, const OpArgs&);
/// @brief ワールドのストリーミング状態を調べる。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult InspectWorldStreaming(OpContext&, const OpArgs&);
/// @brief ワールドのストリーミングを操作する。
/// @note 引数は順に、Op の文脈、Op の引数。結果は OpResult で返す。
[[nodiscard]] OpResult ControlWorldStreaming(OpContext&, const OpArgs&);
} // namespace fbzz::editor
