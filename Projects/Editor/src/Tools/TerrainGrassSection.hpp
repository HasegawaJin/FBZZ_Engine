/// @file    TerrainGrassSection.hpp
/// @brief   Fiber の草を地形の層へ結び付ける設定と、草の層を塗る (消す) ブラシのパネル。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 草は Fiber が持つ地形の層に従う。草を消すときは別の層へ塗り替える。
/// @see Docs/design/terrain-authoring.md
#pragma once
#include <Engine/Scene/Scene.hpp>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief 草の設定 (素材・密度・幅・表示距離) と、草の層の塗布パネル。
class TerrainGrassSection {
public:
    /// @brief 草のブラシが実際に塗る層を決める。
    /// @param[in] erasing 草を消す操作か。
    /// @param[in] eraseLayer 消した先の層。
    /// @param[in] fiberLayer Fiber が草として扱う層。
    /// @param[in] layerCount 地形の層数。
    /// @return 塗る層。範囲外、または消す先が草の層自身なら -1 (塗らない)。
    static int ResolvePaintLayer(bool erasing, int eraseLayer, int fiberLayer, int layerCount);

    /// @return 草の層として選んでいる層番号。Biome の焼き込みと草の有効化が共有する。
    [[nodiscard]] int& GrassLayer() { return m_grassLayer; }

    /// @param[in] ctrlHeld Ctrl が押されているか。押されていれば Grow / Erase を一時的に反転する。
    /// @return 草を消す操作になっているか。
    [[nodiscard]] bool IsErasing(bool ctrlHeld) const { return m_erase != ctrlHeld; }

    /// @return 草を消したときに塗り替える層の番号。負なら未選択。
    [[nodiscard]] int EraseLayer() const { return m_eraseLayer; }

    /// @brief 草の素材・密度などを設定し、草の層を有効にする部分を描く。Biome セクションの中から呼ぶ。
    /// @param[in] target 対象の地形 GO。null なら有効化ボタンは押せない。
    void DrawSetupControls(EditorContext& context, scene::GameObject* target);

    /// @brief 草のブラシのパネルを描く。Fiber が未設定ならその有効化、設定済みなら Grow / Erase の選択を出す。
    /// @param[in] object 対象の地形 GO。null なら何も描かない。
    void DrawPaintContent(EditorContext& context, scene::GameObject* object);

    /// @brief 対象の地形を変えたときなどに結果表示を消す。
    void ClearStatus() { m_status.clear(); }

private:
    int         m_grassLayer = 0;                                          ///< 草の層に使う地形の層番号。
    char        m_material[512] = "Assets/Terrain/Alpine/GrassCards.mat";  ///< 草の素材 (.mat) のパス。
    float       m_density = 4.0f;                                          ///< 1 平方 m (ローカル) あたりの草の密度。
    float       m_bladeWidth = 0.5f;                                       ///< 草 1 本の幅 [m、ローカル]。
    float       m_distance = 80.0f;                                        ///< 草を表示する距離 [m、ワールド]。
    std::string m_status;                                                  ///< 直近の操作結果。"OK" で始まれば成功。
    bool        m_erase = false;                                           ///< true なら草を消す (別の層へ塗り替える)。
    int         m_eraseLayer = -1;                                         ///< 草を消したときに塗り替える層。負なら未選択。
};

} // namespace fbzz::editor
