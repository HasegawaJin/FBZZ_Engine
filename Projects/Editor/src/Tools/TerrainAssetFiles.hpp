/// @file    TerrainAssetFiles.hpp
/// @brief   地形アセット (.terrain) の保存先パスの決定と、その作成・保存・読み込みを行う Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Editor/Op/EditorOperator.hpp>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief オブジェクト名から、まだ使われていない `Assets/Terrain/<名前>.terrain` のアセットパスを決める。
/// @param[in] ctx        プロジェクトルートの取得元。Assets/Terrain が無ければ作る。
/// @param[in] objectName 地形を持つ GameObject の名前。英数字・`_`・`-`・空白以外は `_` へ置き換える。空なら "Terrain"。
/// @return 正規化済みのアセットパス。1 万個を超えて重複したときは最後に試した名前を返す。
[[nodiscard]] std::string UniqueTerrainAssetPath(const EditorContext& ctx, const std::string& objectName);

/// @brief アセットパスを保存 API へ渡せるディスク上のパスへ変換する。
/// @param[in] ctx       プロジェクトルートの取得元。
/// @param[in] assetPath Assets 起点のアセットパス。
[[nodiscard]] std::string TerrainAssetDiskPath(const EditorContext& ctx, const std::string& assetPath);

/// @brief terrain.asset.create / terrain.asset.save / terrain.asset.load を登録する。
/// @param[in,out] registry 登録先。
/// @note Inspector の Create / Save / Load Asset ボタンはこの 3 つを呼ぶだけで、ファイルの読み書きを行わない。
void RegisterTerrainAssetOperators(OperatorRegistry& registry);

} // namespace fbzz::editor
