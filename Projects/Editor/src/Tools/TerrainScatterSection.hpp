/// @file    TerrainScatterSection.hpp
/// @brief   Terrain Authoring パネルの "3. Trees / Rocks Placement" と、配置ルール (間隔・密度・高さ・傾き・向き) の共有設定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 配置ルールは「確定配置の焼き込み」と、配置ブラシのうちメッシュ素材 (非 Paint アセット) の配置の両方が使う。
/// @see Docs/design/terrain-scatter.md
#pragma once
#include "TerrainScatter.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <Engine/Scene/Scene.hpp>
#include <string>

namespace fbzz::editor {

struct EditorContext;
class TerrainMapsSection;

/// @brief 配置ルール。terrain.scatter / terrain.paint_instances の引数と、保存する Paint Mix の元になる。
struct TerrainScatterParams {
    float spacing = 6.0f;                ///< 配置の格子幅 [world m]。
    float density = 1.0f;                ///< 配置の密度 [0, 1]。
    int   seed = 1;                      ///< 乱数の種。
    float minHeight = -100000.0f;        ///< 配置する最小の高さ [world m]。
    float maxHeight = 100000.0f;         ///< 配置する最大の高さ [world m]。
    float minSlope = 0.0f;               ///< 配置する最小の傾き [度]。
    float maxSlope = 40.0f;              ///< 配置する最大の傾き [度]。
    int   layer = -1;                    ///< 配置を限る地面の層。負なら限らない。
    float layerThreshold = 0.25f;        ///< layer の塗りの重みがこの値以上の所へ配置する。
    float minScale = 0.8f;               ///< 大きさの下限。
    float maxScale = 1.2f;               ///< 大きさの上限。
    float minYaw = 0.0f;                 ///< 向き (ヨー) の下限 [度]。
    float maxYaw = 360.0f;               ///< 向き (ヨー) の上限 [度]。
    int   orientation = 0;               ///< 0: 直立、1: 地表の法線、2: 下り坂。
    float downslopeJitter = 0.0f;        ///< 下り坂の向きに足すばらつき [度]。
    float embedDepth = 0.0f;             ///< 地面へ埋める深さ [world m]。
    int   maxInstances = 100000;         ///< 配置数の上限。
    int   maxPlacementsPerCell = 0;      ///< 128 m セルあたりの配置数の上限。0 なら無制限。
};

/// @brief 配置の焼き込みセクションと、配置ルールの共有設定。
class TerrainScatterSection {
public:
    /// @brief セクション "3. Trees / Rocks Placement" を描く。焼き込みは terrain.scatter を呼ぶ。
    /// @param[in] terrainObject 配置先の地形 GO。null なら焼き込みは押せない。
    /// @param[in,out] maps 密度マスクの重ね描きを依頼するマップのセクション。
    void DrawBakeSection(EditorContext& context, scene::GameObject* terrainObject, TerrainMapsSection& maps);

    /// @brief 配置ルール (種・高さ・傾き・層・大きさ・向き・上限) の入力欄を描く。
    /// @param[in] terrainObject 配置先の地形 GO。null でもよい。
    void DrawSettings(scene::GameObject* terrainObject);

    /// @brief 配置ルールをオペレーターの引数へ変換する。
    /// @param[in] terrainId 配置先の地形の GUID。
    /// @param[in] targetId 焼き込み先の GO の GUID。空なら対象と素材を設定しない。
    [[nodiscard]] OpArgs MakeArguments(const std::string& terrainId, const std::string& targetId) const;

    /// @brief 配置ルールを Paint Mix の保存形式へ書き出す。minimumDistance は呼び出し側が設定する。
    /// @param[out] out 書き出し先。
    void ExportTo(TerrainScatterSettings& out) const;

    /// @brief Paint Mix の保存形式から配置ルールを読み込む。minimumDistance は呼び出し側が扱う。
    /// @param[in] settings 読み込む保存形式の設定。
    void ImportFrom(const TerrainScatterSettings& settings);

    /// @return 配置ルール。配置ブラシの面積フィルターと個体の編集も同じ値を読む。
    [[nodiscard]] TerrainScatterParams& Params() { return m_params; }
    [[nodiscard]] const TerrainScatterParams& Params() const { return m_params; }

    /// @return 配置まわりの直近の操作結果。配置ブラシと個体の編集も同じ欄へ書く。
    [[nodiscard]] std::string& Status() { return m_scatterStatus; }

    /// @return 配置密度マップの現在のパス。
    [[nodiscard]] const char* DensityMapPath() const { return m_scatterDensityMap; }

    /// @brief 対象の地形を変えたときなどに結果表示を消す。
    void ClearStatus() { m_scatterStatus.clear(); }

    /// @brief シーンが変わったときに結果表示と焼き込み先の選択を消す。
    void ResetForScene();

private:
    TerrainScatterParams m_params;            ///< 配置ルール。
    std::string m_scatterTargetId;            ///< 焼き込み先の GO の GUID。
    char        m_scatterSource[512] = {};    ///< 配置するモデルのテンプレート (.terrainpaint / .meshinstances)。空なら対象の現在のテンプレート。
    char        m_scatterDensityMap[512] = {}; ///< 配置密度マップ (任意) のパス。
    std::string m_scatterStatus;              ///< 直近の操作結果。"OK" で始まれば成功。
};

} // namespace fbzz::editor
