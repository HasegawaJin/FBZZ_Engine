/// @file    TerrainInstanceEditor.hpp
/// @brief   配置済みの個体 (木・岩・草) の選択・ギズモでの移動・数値編集と、範囲単位の調整 (地面へ合わせ直し・間引き・拡縮・置換)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 個体の変更は terrain.edit_instances オペレーターで行い、Undo は 1 操作 1 件。パレット・プレビュー・範囲は TerrainInstancePaint と共有する。
/// @see Docs/design/terrain-scatter.md
#pragma once
#include "TerrainToolState.hpp"
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <cstdint>
#include <string>
#include <imgui.h>

namespace fbzz::editor {

struct EditorContext;
class TerrainInstancePaint;
class TerrainScatterSection;

/// @brief 置いた個体の編集。Scene View のクリックで個体を選び、ギズモと数値で動かす。
class TerrainInstanceEditor {
public:
    /// @param[in] state 部品が共有する操作状態。このクラスより長く生きること。
    /// @param[in] paint パレット・プレビュー・範囲を共有する配置ブラシ。このクラスを所有する。
    /// @param[in] scatter 配置ルールと結果表示。このクラスより長く生きること。
    TerrainInstanceEditor(TerrainToolState& state, TerrainInstancePaint& paint, TerrainScatterSection& scatter);

    /// @return 指定した所有者の指定 ID の個体が有効に存在し、選択できるか。
    [[nodiscard]] bool IsSelectable(EditorContext& context, const std::string& ownerId, std::uint32_t id) const;

    /// @brief 個体を選び、ツールを個体選択モードで有効にする。
    /// @param[in,out] context Editor の共有コンテキスト。
    /// @param[in] ownerId 個体を持つ所有者の ID。
    /// @param[in] id 所有者内の個体 ID。
    /// @pre IsSelectable が true を返していること。
    void BeginSelection(EditorContext& context, const std::string& ownerId, std::uint32_t id);

    /// @brief 選択を解除する。
    void ClearSelection();

    /// @brief 調整の適用範囲を選ぶ。0: 最後のブラシ位置、1: 範囲、2: 地形全体、3: 選択した個体。
    /// @param[in] scope 適用範囲。0: 最後のブラシ位置、1: 範囲、2: 地形全体、3: 選択した個体。
    void SetEditScope(int scope) { m_editScope = scope; }

    /// @brief 個体選択モードの 1 フレーム分の入力処理。W / E / R でギズモを切り替え、ギズモを操作し、クリックで個体を選ぶ。
    /// @param[in] origin ビューポートの左上スクリーン座標。
    /// @param[in] size ビューポートの寸法。
    /// @param[in] hovered ビューポートにカーソルがあるか。
    void UpdateSelection(EditorContext& context, const renderer::Camera& camera, const ImVec2& origin, const ImVec2& size, bool hovered);

    /// @brief 選択した個体の位置・回転・拡縮の入力欄とギズモの種類の選択を描く。
    /// @param[in,out] context Editor の共有コンテキスト。
    void DrawSelectionControls(EditorContext& context);

    /// @brief "Adjust existing objects" 見出しと、範囲単位の調整ボタンを描く。
    /// @param[in,out] context Editor の共有コンテキスト。
    void DrawAdjustments(EditorContext& context);

private:
    /// @brief 選択中の個体の所有者が今も編集可能か確かめる。無効なら選択を解除し、配置の版が変わっていれば個体を探し直す。
    /// @param[in,out] context エディターコンテキスト。
    void RefreshSelection(EditorContext& context);
    /// @brief 編集中の下書きの姿勢を、配置前プレビューの入力へ載せる。下書きが非有限またはスケールがほぼ 0 なら載せない。
    /// @param[in,out] context エディターコンテキスト。
    void PublishPreview(EditorContext& context);

    /// @brief terrain.edit_instances を呼ぶ。
    /// @param[in] action "reground" / "thin" / "scale" / "replace" / "transform"。
    void ApplyAdjustment(EditorContext& context, const std::string& action);

    TerrainToolState&      m_state;   ///< 共有状態 (ブラシ・選択中の地形)。
    TerrainInstancePaint&  m_paint;   ///< パレット・プレビュー・範囲を共有する配置ブラシ。
    TerrainScatterSection& m_scatter; ///< 配置ルールと結果表示。

    int           m_editScope = 0;          ///< 調整の適用範囲。0: 最後のブラシ位置、1: 範囲、2: 地形全体、3: 選択した個体。
    float         m_editKeep = 0.7f;        ///< 間引きで残す割合 [0, 1]。
    float         m_editScale = 1.0f;       ///< 大きさの倍率。
    float         m_editHeight = 1.0f;      ///< 高さの倍率。
    std::string   m_instanceOwner;          ///< 選択した個体を持つ GO の GUID。空なら未選択。
    std::uint32_t m_instanceId = 0;         ///< 選択した個体の ID。0 なら未選択。
    std::uint64_t m_instanceRevision = 0;   ///< 選択を更新したときの個体集合の版。
    std::uint64_t m_instanceLifetime = 0;   ///< 選択したときの InstancedMeshComponent の寿命番号。
    renderer::InstancePlacement m_instanceDraft;    ///< ギズモや数値入力で編集中の配置。確定前の見た目にも使う。
    renderer::InstancePlacement m_instanceOriginal; ///< 選択した時点の配置。プレビューの差分判定とリセットの戻り先に使う。
    bool          m_instanceDragging = false; ///< ギズモをドラッグ中か。
    int           m_instanceGizmo = 0;      ///< ギズモの種類。0: 移動、1: 回転、2: 拡縮。
};

} // namespace fbzz::editor
