/// @file    TerrainBiomeSection.hpp
/// @brief   Terrain Authoring パネルの "2. Grass / Rock / Snow" と "Layer Mask PNG"。高さ・斜面の規則を地形の層へ焼き込む。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-authoring.md
#pragma once
#include "TerrainGrassSection.hpp"
#include <Engine/Scene/Scene.hpp>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief 標高・斜面による層の焼き込みと、マスク画像による層の塗りの設定・操作・結果表示。
class TerrainBiomeSection {
public:
    /// @param[in] grass 草の設定。草の層の番号と有効化の画面を共有する。このクラスより長く生きること。
    explicit TerrainBiomeSection(TerrainGrassSection& grass);

    /// @brief セクションを描く。焼き込みは terrain.biome.bake、マスクは terrain.layer.import_mask を呼ぶ。
    /// @param[in] target 対象の地形 GO。null なら操作ボタンは押せない。
    void Draw(EditorContext& context, scene::GameObject* target);

    /// @brief 対象の地形を変えたときなどに結果表示を消す。
    void ClearStatus();

private:
    TerrainGrassSection& m_grass;             ///< 草の設定 (草の層の番号を共有)。
    int          m_biomeRockLayer = 1;        ///< 岩にする層。
    int          m_biomeSnowLayer = 2;        ///< 雪にする層。
    float        m_biomeSnowHeight = 420.0f;  ///< 雪が乗り始める高さ [m、ワールド]。
    float        m_biomeSnowFade = 60.0f;     ///< 雪の境目をぼかす幅 [m]。
    float        m_biomeRockSlope = 38.0f;    ///< 岩になり始める斜面の角度 [度]。
    float        m_biomeSlopeFade = 10.0f;    ///< 岩の境目をぼかす角度の幅 [度]。
    std::string  m_biomeStatus;               ///< 焼き込みの結果。
    char         m_layerMaskPath[512] = {};   ///< マスク画像のパス。
    int          m_layerMaskLayer = 0;        ///< マスクで塗る層。
    float        m_layerMaskStrength = 1.0f;  ///< マスクの強さ。
    bool         m_layerMaskInvert = false;   ///< マスクの白黒を反転するか。
    std::string  m_layerMaskStatus;           ///< マスク取り込みの結果。
};

} // namespace fbzz::editor
