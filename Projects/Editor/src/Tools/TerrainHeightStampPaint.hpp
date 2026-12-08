/// @file    TerrainHeightStampPaint.hpp
/// @brief   高さ画像を地形へ 1 クリックで貼り付けるスタンプブラシ (Paint モードの "HeightMap Stamp" 対象)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 貼り付けは terrain.heightmap.stamp オペレーターで行い、Undo は 1 クリック 1 件。
/// @see Docs/design/terrain-authoring.md
#pragma once
#include "TerrainAuthoring.hpp"
#include "TerrainToolState.hpp"
#include <Graphics/Frame/View/Camera.hpp>
#include <string>
#include <imgui.h>

namespace fbzz::editor {

struct EditorContext;

/// @brief 高さ画像のスタンプ。画像・寸法・回転・合成方法を持ち、クリックで選択中の地形へ貼る。
class TerrainHeightStampPaint {
public:
    /// @param[in] state 部品が共有する操作状態。このクラスより長く生きること。
    explicit TerrainHeightStampPaint(TerrainToolState& state);

    /// @brief パネル (画像・寸法・回転・高さ・合成方法・強度) を描く。
    void DrawContent();

    /// @brief [ / ] キーでスタンプの寸法を、Shift 併用で強度を変える。
    /// @param[in] decrease [ が押されたか。[ を優先する。
    /// @param[in] increase ] が押されたか。
    /// @param[in] shift Shift が押されているか。
    void StepByKeys(bool decrease, bool increase, bool shift);

    /// @brief クリックした位置へ画像を 1 回貼る。選択中の地形の上でなければ何もしない。
    /// @param[in] pressed このフレームで左ボタンが押されたか。
    void PasteAtHit(EditorContext& context, bool pressed);

    /// @brief 貼り付ける範囲の外形と、縁のフェードが終わる内側の外形を地表に沿って描く。
    /// @param[in] viewportMin ビューポートの左上スクリーン座標。
    /// @param[in] viewportSize ビューポートの寸法。
    /// @param[in] camera 投影に使うカメラ。
    void DrawPreview(const ImVec2& viewportMin, const ImVec2& viewportSize, const renderer::Camera& camera) const;

    /// @brief 対象の地形を変えたときなどに結果表示を消す。
    void ClearStatus() { m_status.clear(); }

    /// @return 現在のスタンプ設定。
    [[nodiscard]] const TerrainHeightStampSettings& Settings() const { return m_settings; }

private:
    TerrainToolState&          m_state;                ///< 共有状態 (当たった地形・選択中の地形)。
    char                       m_path[512] = {};       ///< 画像 (PNG / TGA / DDS) のパス。
    TerrainHeightStampSettings m_settings;             ///< 寸法・回転・高さ・合成方法・強度・縁のフェード。
    bool                       m_unipolar = true;      ///< true なら黒を 0 とする。false なら灰色を 0 とする。
    bool                       m_anchor = true;        ///< 加算以外の合成で、クリックした点の高さを基準にするか。
    std::string                m_status;               ///< 直近の貼り付け結果。"OK" で始まれば成功。
};

} // namespace fbzz::editor
