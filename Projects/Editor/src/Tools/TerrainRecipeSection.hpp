/// @file    TerrainRecipeSection.hpp
/// @brief   Terrain Authoring パネルの "Terrain Recipe"。マップ・流路・素材ルール・植生の設定を .terrainrecipe.toml へ保存・読込する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note レシピの内容は TerrainMapsSection / TerrainFlowSection の設定そのもの。両者の friend としてそのまま読み書きする。
/// @see Docs/design/terrain-authoring.md
#pragma once
#include <Engine/Scene/Scene.hpp>
#include <string>

namespace fbzz::editor {

struct EditorContext;
class OpData;
class TerrainFlowSection;
class TerrainMapsSection;

/// @brief レシピの保存先パスと結果表示。設定の保存・復元を行う。
class TerrainRecipeSection {
public:
    /// @brief 木 "Terrain Recipe" を描く。保存は terrain.recipe.save、読込は terrain.recipe.load を呼ぶ。
    /// @param[in] target 対象の地形 GO。null でも保存・読込はできる (層の範囲チェックを省く)。
    /// @param[in,out] maps 読込結果を書き戻すマップの設定。
    /// @param[in,out] flow 読込結果を書き戻す流路・素材ルールの設定。
    void Draw(EditorContext& context, scene::GameObject* target, TerrainMapsSection& maps, TerrainFlowSection& flow);

private:
    /// @brief 現在の設定を保存用のデータへ集める。
    /// @param[in] terrain 層の範囲チェックに使う。null なら素材ルールの範囲を検証しない。
    static OpData Capture(const scene::TerrainComponent* terrain, const TerrainMapsSection& mapSection, const TerrainFlowSection& flowSection);

    /// @brief 読込んだレシピを設定へ戻す。無いキーは現在の値を残す。滝の設定は既定値へ戻してから読む。
    /// @param[in] recipe 読み込んだレシピ。
    /// @param[in,out] mapSection 値を戻すマップのセクション。
    /// @param[in,out] flowSection 値を戻す流路のセクション。
    static void Restore(const OpData& recipe, TerrainMapsSection& mapSection, TerrainFlowSection& flowSection);

    char        m_terrainRecipePath[512] = "Assets/Terrain/Recipes/RiverValley.terrainrecipe.toml"; ///< レシピファイルのパス。
    std::string m_terrainRecipeStatus;                                                               ///< 保存・読込の結果。
};

} // namespace fbzz::editor
