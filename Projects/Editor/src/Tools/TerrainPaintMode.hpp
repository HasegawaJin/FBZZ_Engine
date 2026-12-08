/// @file    TerrainPaintMode.hpp
/// @brief   地形の塗りモード。塗る対象の切替、地面マテリアル層の選択と塗布、草の層の塗布を持つ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 配置物・高さスタンプ・草の設定画面は、それぞれ TerrainInstancePaint / TerrainHeightStampPaint / TerrainGrassSection が持つ。
/// @see Docs/design/terrain-layers.md
#pragma once
#include "TerrainToolState.hpp"
#include <Engine/Scene/Scene.hpp>
#include <cstdint>
#include <string>

namespace fbzz::editor {

struct EditorContext;
class TerrainStrokeRecorder;

/// @brief Paint モード。地面マテリアル層への塗布と、塗る対象 (Materials / Grass / Objects / HeightMap) の切替を行う。
class TerrainPaintMode {
public:
    /// @param[in] state 部品が共有する操作状態。このクラスより長く生きること。
    explicit TerrainPaintMode(TerrainToolState& state);

    /// @return 塗る地面マテリアル層の番号。描く地形の層数 - 1 へ丸められる。
    [[nodiscard]] std::uint32_t Layer() const { return m_layer; }

    /// @brief 塗る層を選ぶ。塗る対象は地面マテリアルへ切り替わる。
    /// @param[in] layer 塗る層の番号。
    void SetLayer(std::uint32_t layer);

    /// @return ステータス表示用の名前。対象ごとに "Grass" / "Placement Brush" / "HeightMap Stamp" / "Layer N"。
    [[nodiscard]] std::string StatusLabel() const;

    /// @brief 塗る対象のコンボを描く。変更時は進行中のストロークを先に確定する。
    /// @param[in,out] stroke 確定する進行中のストローク。
    void DrawTargetCombo(EditorContext& context, TerrainStrokeRecorder& stroke);

    /// @brief 地面マテリアルの層の一覧を描き、塗る層を選ばせる。
    /// @param[in,out] scene 対象のシーン。
    void DrawMaterialLayers(scene::Scene& scene);

    /// @brief ブラシ範囲に重なる全地形の選択層へ 1 回ぶん塗る。
    /// @param[in] input ブラシの位置・半径・強さなどの入力。
    /// @note 隣接する地形は層の並びが違い得るため、マテリアルのパスで層を解決する。
    /// @return 塗りが変わったか。
    bool ApplyMaterialDab(const TerrainDabInput& input);

    /// @brief カーソル下の地形だけに草の層を塗る (または消す)。
    /// @param[in] grassLayer 塗る層。消すときは消した先の層。
    /// @return 塗りが変わったか。
    bool ApplyGrassDab(const TerrainDabInput& input, int grassLayer);

private:
    TerrainToolState& m_state;   ///< 共有状態 (塗る対象・当たった地形)。
    std::uint32_t     m_layer = 0; ///< 塗る地面マテリアル層。参照地形の層数 - 1 へ丸める。
};

} // namespace fbzz::editor
