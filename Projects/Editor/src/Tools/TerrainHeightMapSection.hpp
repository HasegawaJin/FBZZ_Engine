/// @file    TerrainHeightMapSection.hpp
/// @brief   Terrain Authoring パネルの "1. HeightMap Import / Export"。高さ画像の取り込み・書き出しと Alpine スターター。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-authoring.md
#pragma once
#include <Engine/Scene/Scene.hpp>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief 高さ画像の取り込みと書き出しの設定・操作・結果表示。
class TerrainHeightMapSection {
public:
    /// @brief セクションを描く。取り込みは terrain.heightmap.import、スターターは terrain.alpine.setup を呼ぶ。
    /// @param[in] targetObject 対象の地形 GO。null なら操作ボタンは押せない。
    void Draw(EditorContext& context, scene::GameObject* targetObject);

    /// @brief 対象の地形を変えたときなどに結果表示を消す。
    void ClearStatus();

private:
    char        m_heightMapPath[512] = {};     ///< 取り込む画像 (PNG / TGA / DDS) のパス。
    char        m_heightMapExport[512] = {};   ///< 書き出す 16 bit PNG のパス。
    int         m_heightMapUnipolar = 1;       ///< 1: [0,maxH]、0: [-maxH,+maxH]。
    std::string m_heightMapStatus;             ///< 取り込み・スターターの結果。
    std::string m_heightMapExportStatus;       ///< 書き出しの結果。
    bool        m_heightMapResize = false;     ///< 取り込み時に地形の寸法も設定するか。
    int         m_heightMapColumns = 513;      ///< 取り込み時に設定する列数。
    int         m_heightMapRows = 513;         ///< 取り込み時に設定する行数。
    float       m_heightMapCellSize = 4.0f;    ///< 取り込み時に設定するセル幅 [m]。
    float       m_heightMapMaxHeight = 640.0f; ///< 取り込み時に設定する最大高さ [m]。
};

} // namespace fbzz::editor
