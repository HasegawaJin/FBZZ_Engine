/// @file    TerrainPaintEditing.hpp
/// @brief   Paint 素材の作成・編集を Operator と共有する引数変換。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#pragma once
#include <Engine/Asset/Terrain/TerrainPaintAsset.hpp>
#include <Editor/Op/EditorOperator.hpp>

namespace fbzz::editor {
/// @brief Paint アセットを Op の引数へ変換する。
/// @param[in] path アセットのパス。
/// @param[in] asset 変換するアセット。
/// @return 名前・分類・パーツ・配置設定と、競合の検出に使う expected を持つ引数。
[[nodiscard]] OpArgs TerrainPaintAssetArguments(const std::string& path, const asset::TerrainPaintAsset& asset);
/// @brief Paint アセットの内容から、競合の検出に使う指紋を求める。
/// @param[in] asset 対象のアセット。
/// @return 名前・分類・パーツ・LOD 高さ・配置設定をまとめた 64 ビットの値を 10 進文字列にしたもの。
[[nodiscard]] std::string TerrainPaintAssetFingerprint(const asset::TerrainPaintAsset& asset);
/// @brief Paint アセットの作成・編集 Op を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterTerrainPaintAssetOperators(OperatorRegistry& registry);
} // namespace fbzz::editor
