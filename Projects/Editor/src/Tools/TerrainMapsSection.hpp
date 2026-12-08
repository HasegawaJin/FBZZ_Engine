/// @file    TerrainMapsSection.hpp
/// @brief   Terrain Authoring パネルの "Shape & Density Maps"。地形の形から作るマップのプレビュー・書き出し・層への焼き込みと、Scene View への重ね描き。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note レシピ (TerrainRecipeSection) と流路 (TerrainFlowSection) は同じ見出しの中に描かれるため、Draw の引数で受け取る。
/// @see Docs/design/terrain-authoring.md
#pragma once
#include "TerrainAuthoring.hpp"
#include "TerrainToolState.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <string>
#include <vector>
#include <imgui.h>

namespace fbzz::editor {

struct EditorContext;
class TerrainFlowSection;
class TerrainRecipeSection;

/// @brief マップ (高さ・斜面・凹凸・流れ・粗さ・配置密度) の設定・プレビュー・焼き込みと、その Scene View 上の重ね描き。
class TerrainMapsSection {
public:
    /// @param[in] state 部品が共有する操作状態。このクラスより長く生きること。
    explicit TerrainMapsSection(TerrainToolState& state);

    /// @brief セクションを描く。内部でレシピと流路のセクションも描く。
    /// @param[in] target 対象の地形 GO。null なら操作ボタンは押せない。
    void Draw(EditorContext& context, scene::GameObject* target, TerrainRecipeSection& recipe, TerrainFlowSection& flow);

    /// @brief マップの重ね描きを Scene View へ描く。地形やマップが古くなっていれば描かず、必要なら再生成を促す。
    /// @param[in] densityMapPath 配置密度マップの現在のパス。密度マスクの重ね描きがこのパスで作られたものか照合する。
    void DrawOverlay(EditorContext& context, const renderer::Camera& camera, const ImVec2& origin, const ImVec2& size,
                     const char* densityMapPath);

    /// @brief 配置密度マップを読み込み、Scene View へ密度マスクとして重ねる。
    /// @param[in] projectRoot プロジェクトのルート。
    /// @param[in] path 密度マップの参照。
    /// @param[in] terrain マップを重ねる地形。null なら失敗。
    /// @return 読み込めたら true。失敗時はマスクを空にする。
    bool ShowDensityMask(const std::string& projectRoot, const char* path, const scene::TerrainComponent* terrain);

    /// @brief 生成したマップのプレビューを消す。
    void ClearPreview() { m_mapPreview.clear(); }

    /// @brief 対象の地形を変えたときなどにプレビュー・密度マスク・結果表示を消す。
    void ClearStatus();

private:
    friend class TerrainRecipeSection; // レシピはマップの設定をそのまま保存・復元する。

    /// @brief 重ね描きの種類。
    enum class MapOverlay { OFF, GENERATED, SAVED_LAYER, DENSITY_MASK };

    /// @brief 重ね描きの 1 標本。地形ローカルの位置とマップの値。
    struct MapOverlaySample {
        math::Vector3 local;      ///< 標本の地形ローカル座標。
        float value = 0.0f;       ///< マップの値 [0, 1]。
        bool valid = false;       ///< 穴や非有限値でなく描けるか。
    };

    /// @brief 重ね描きの標本の使い回し。地形・版・種類が変わったら作り直す。
    struct MapOverlayCache {
        MapOverlay source = MapOverlay::OFF;      ///< 標本を作った重ね描きの種類。
        std::string terrain;                      ///< 標本を作った地形の GUID。
        std::uint64_t lifetime = 0;               ///< 標本を作ったときの TerrainComponent の寿命番号。
        std::uint64_t surface = 0;                ///< 標本を作ったときの表面の版。
        std::uint64_t vegetation = 0;             ///< 標本を作ったときの植生の版。
        int layer = -1;                           ///< 標本を作った層。層の重ね描きでなければ -1。
        std::vector<MapOverlaySample> samples;    ///< 標本の列。
    };

    /// @return 設定が変わったら true。
    bool DrawHabitat(scene::GameObject* target);

    TerrainToolState&      m_state;                           ///< 共有状態 (選択中の地形・シーン世代)。
    TerrainMapSettings     m_mapSettings;                     ///< 解像度・半径・流れ・密度の設定。
    int                    m_mapChannel = static_cast<int>(TerrainMapChannel::DENSITY); ///< プレビューするマップの種類。
    int                    m_mapLayer = 0;                    ///< マップを焼き込む層。
    float                  m_mapStrength = 1.0f;              ///< 焼き込みの強さ。
    bool                   m_mapIncludeNeighbors = true;      ///< 隣接する地形も含めて解析するか。
    bool                   m_flowCustomCenter = false;        ///< 流れの詳細範囲の中心を手入力するか。
    TerrainHabitatSettings m_habitat;                         ///< 植生のまとまり・水辺・道の設定。
    char                   m_mapExportPath[512] = {};         ///< 16 bit PNG の書き出し先。
    std::string            m_mapPreview;                      ///< 生成したプレビュー (8 bit 灰色の 16 進文字列)。空なら未生成。
    MapOverlay             m_mapOverlay = MapOverlay::OFF;    ///< Scene View への重ね描きの種類。
    int                    m_mapOverlayLayer = 0;             ///< 保存済みの層の重ね描きで表示する層。
    std::uint64_t          m_mapPreviewLifetime = 0;          ///< プレビューを作ったときの TerrainComponent の寿命番号。
    std::uint64_t          m_mapPreviewSurface = 0;           ///< プレビューを作ったときの表面の版。
    std::uint64_t          m_mapPreviewVegetation = 0;        ///< プレビューを作ったときの植生の版。
    std::uint64_t          m_mapPreviewUndo = 0;              ///< プレビューを作ったときの Undo 履歴の版。
    math::Matrix4          m_mapPreviewWorld = math::Matrix4::Identity(); ///< プレビューを作ったときの地形のワールド行列。
    TerrainMapRaster       m_densityPreview;                  ///< 重ね描きする配置密度マップ。
    std::string            m_densityPreviewPath;              ///< m_densityPreview を読み込んだパス。
    MapOverlayCache        m_mapOverlayCache;                 ///< 重ね描きの標本。
    std::string            m_mapStatus;                       ///< マップの操作結果。
};

} // namespace fbzz::editor
