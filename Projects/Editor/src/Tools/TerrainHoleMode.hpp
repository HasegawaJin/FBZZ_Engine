/// @file    TerrainHoleMode.hpp
/// @brief   地形の穴モード。ブラシ円にセル中心が入るセルの穴を切る / 埋める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-caves.md
#pragma once
#include "TerrainToolState.hpp"
#include <Engine/Scene/Scene.hpp>
#include <string>

namespace fbzz::editor {

/// @brief Hole モード。Cut / Fill の選択、穴の数の表示、ブラシの適用を行う。
class TerrainHoleMode {
public:
    /// @param[in] state 部品が共有する操作状態。このクラスより長く生きること。
    explicit TerrainHoleMode(TerrainToolState& state);

    /// @param[in] ctrlHeld Ctrl が押されているか。押されていれば Cut / Fill を一時的に反転する。
    /// @return 穴を埋める操作になっているか。false なら穴を切る。
    [[nodiscard]] bool IsFilling(bool ctrlHeld) const { return m_fill != ctrlHeld; }

    /// @return ステータス表示用の名前。"Cut Hole" / "Fill Hole"。
    [[nodiscard]] std::string StatusLabel() const;

    /// @brief パネル (Cut / Fill と穴セルの数) を描く。
    /// @param[in,out] scene 対象のシーン。
    void DrawContent(scene::Scene& scene);

    /// @brief ブラシ範囲に重なる全地形へ 1 回ぶん適用する。メッシュは作り直し、コライダーは確定時に 1 回だけ作り直す。
    /// @param[in] input ブラシの位置・半径・強さなどの入力。
    /// @return 穴が変わったか。
    bool ApplyDab(const TerrainDabInput& input);

private:
    TerrainToolState& m_state; ///< 共有状態 (当たった地形)。
    bool              m_fill = false; ///< true なら穴を埋める。false なら切る。
};

} // namespace fbzz::editor
