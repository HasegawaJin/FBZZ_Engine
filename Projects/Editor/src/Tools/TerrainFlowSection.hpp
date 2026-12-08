/// @file    TerrainFlowSection.hpp
/// @brief   Terrain Authoring パネルの "Flow Channels" と "Material Rules"。水の流路の切り出しと、地形の形による素材の焼き込み。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 流路のプレビュー (切り・盛り・保護・水路・滝) は Scene View に重ねて描く。Undo や対象地形が変わったら消す。
/// @see Docs/design/terrain-authoring.md
#pragma once
#include "TerrainAuthoring.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <array>
#include <cstddef>
#include <string>
#include <vector>
#include <imgui.h>

namespace fbzz::editor {

struct EditorContext;
class OpArgs;
class OpData;
class TerrainRecipeSection;

/// @brief 流路の設定・プレビュー・適用と、素材ルールの設定・焼き込み。
class TerrainFlowSection {
public:
    /// @brief 2 つの木 (Flow Channels / Material Rules) を描く。
    /// @param[in] target 対象の地形 GO。null なら操作ボタンは押せない。
    /// @param[in] mapArgs マップ設定の共通引数 (対象・範囲・解像度)。
    /// @return 流路を適用したとき true。呼び出し側はマップのプレビューを作り直させる。
    bool Draw(EditorContext& context, scene::GameObject* target, const OpArgs& mapArgs);

    /// @brief 流路のプレビューと結果表示をすべて消す。
    void ClearStatus();

    /// @brief 流路のプレビューだけを消す。
    void ClearPreview();

    /// @brief プレビューを作った後に Undo 履歴が動いていたらプレビューを消す。
    /// @param[in,out] context Editor の共有コンテキスト。
    void ClearPreviewIfStale(EditorContext& context);

    /// @brief 流路のプレビューを Scene View へ重ねて描く。
    /// @param[in] camera 投影に使うカメラ。
    /// @param[in] origin ビューポートの左上スクリーン座標。
    /// @param[in] size ビューポートの寸法。
    void DrawPreview(const renderer::Camera& camera, const ImVec2& origin, const ImVec2& size) const;

private:
    friend class TerrainRecipeSection; // レシピは流路・素材ルールの設定をそのまま保存・復元する。

    /// @brief 計画結果から、競合検出用の expected と、掘削・堆積・保護の点、水面の線を取り込む。
    /// @param[in] data 計画の Op が返したデータ。
    void CapturePreview(const OpData& data);

    bool        m_flowBuildWater = true;            ///< 水路と共有の土手まで作るか。false なら切り込みだけ。
    bool        m_flowBuildWaterfalls = false;      ///< 湖から落ちる滝を作るか。
    float       m_flowWaterfallDrop = DEFAULT_WATERFALL_DROP;   ///< 滝とみなす最小の落差 [m]。
    float       m_flowWaterfallGrade = DEFAULT_WATERFALL_GRADE; ///< 滝とみなす最小の勾配 (落差 / 水平距離)。
    char        m_flowWaterMaterial[512] = {};      ///< 川の素材 (任意)。
    TerrainFlowCarveSettings m_flowCarve;           ///< 流路の切り出し設定。
    std::vector<TerrainMaterialRule> m_naturalMaterials{TERRAIN_NATURAL_MATERIAL_RULES.begin(), TERRAIN_NATURAL_MATERIAL_RULES.end()}; ///< 素材ルール。
    float       m_naturalStrength = 1.0f;           ///< 素材の混ぜ具合。
    float       m_naturalProtectedThreshold = 0.35f; ///< 保護する層とみなす重みの下限。
    std::vector<int> m_naturalProtectedLayers{-1};  ///< 保護する既存の層。負は未設定。
    char        m_naturalProtectionMask[512] = {};  ///< 保護マスク画像のパス。白い所の塗りを保つ。
    std::string m_flowCarveStatus;                  ///< 流路のプレビュー・適用の結果。
    std::string m_naturalMaterialStatus;            ///< 素材ルールの焼き込み結果。
    std::string m_flowExpected;                     ///< プレビューが返した期待値。適用時に照合する。空ならプレビューなし。
    std::size_t m_flowOverlayUndoRevision = 0;      ///< プレビューを作ったときの Undo 履歴の版。
    bool        m_flowPreviewReady = false;         ///< プレビューが切り込み上限に収まり、適用できるか。
    std::array<std::vector<math::Vector3>, 3> m_flowPreviewPoints; ///< 切り・盛り・保護の点。
    std::vector<std::vector<math::Vector3>> m_flowPreviewWater;    ///< 水路の折れ線。
    std::vector<std::array<math::Vector3, 2>> m_flowPreviewWaterfalls;        ///< 滝の落ち口と足元。
    std::vector<std::array<math::Vector3, 2>> m_flowPreviewWaterfallSections; ///< 滝の幅の両端。
};

} // namespace fbzz::editor
