/// @file    TerrainSculptMode.hpp
/// @brief   地形の高さ彫刻モード。ブラシの種類・修飾キーによる一時切替・Ramp (坂) を持つ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ブラシ半径・強度・減衰は全モードで共有する TerrainToolState::brush を使う。
/// @see Docs/design/terrain-layers.md
#pragma once
#include "TerrainBrush.hpp"
#include "TerrainToolState.hpp"
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <string>
#include <imgui.h>

namespace fbzz::editor {

struct EditorContext;
class TerrainStrokeRecorder;

/// @brief Sculpt モード。通常のブラシ 9 種と Ramp を切り替え、ブラシの適用とパネル表示を行う。
class TerrainSculptMode {
public:
    /// @param[in] state 部品が共有する操作状態。このクラスより長く生きること。
    explicit TerrainSculptMode(TerrainToolState& state);

    /// @return ブラシ種別の表示名。範囲外は "?"。
    static const char* Label(TerrainSculptOp op);

    /// @brief Ramp の線分を標本化する点の数。長い坂が途中で横切る地形を取りこぼさないために使う。
    /// @param[in] lengthWorld 始点から終点までの XZ 距離 [m]。
    /// @param[in] radius ブラシ半径 [m]。0.5 m 未満は 0.5 m として扱う。
    /// @return 標本数。両端を含み [3, 256] に収める。
    static int RampSampleCount(float lengthWorld, float radius);

    /// @brief ブラシ種別を選ぶ。Ramp は解除される。
    /// @param[in] op 選ぶブラシ種別。
    void SelectOp(TerrainSculptOp op);

    /// @return パネルで選んだブラシ種別。修飾キーの一時切替は含まない。
    [[nodiscard]] TerrainSculptOp SelectedOp() const { return m_selected; }

    /// @return Ramp を選んでいるか。
    [[nodiscard]] bool IsRamp() const { return m_ramp; }

    /// @return Ramp の線分をドラッグ中か。
    [[nodiscard]] bool IsRampDragging() const { return m_rampDragging; }

    /// @return ステータス表示用の名前。Ramp 中は "Ramp"。
    [[nodiscard]] std::string StatusLabel() const;

    /// @brief パネル (ブラシ種別の選択と種別ごとの設定) を描く。
    void DrawContent();

    /// @brief 修飾キーによる一時上書きを更新する。Ctrl+drag=Lower、Shift+drag=Smooth。Ramp 中は上書きしない。
    /// @param[in] viewportHovered ビューポートにカーソルがあるか。
    void UpdateModifierOverride(bool viewportHovered);

    /// @brief ブラシ範囲に重なる全地形へ 1 回ぶん適用する。
    /// @param[in] input ブラシの位置・半径・強さなどの入力。
    /// @return 高さが変わったか。
    bool ApplyDab(const TerrainDabInput& input);

    /// @brief ストロークの終わりで Flatten の基準高さの固定を解く。
    void EndStroke();

    /// @brief シーンが変わったときに進行中の操作 (Ramp のドラッグ・Flatten の固定) を捨てる。
    void ResetStroke();

    /// @brief Ramp の押下・ドラッグ・確定。確定時に重なる全地形へ坂を作り、1 つの Undo にまとめる。
    /// @param[in,out] stroke 変更前の記録先。
    void UpdateRamp(EditorContext& context, TerrainStrokeRecorder& stroke, bool mousePressed, bool mouseReleased);

    /// @brief Ramp の線分と幅をビューポートに描く。
    /// @param[in] viewportMin ビューポートの左上スクリーン座標。
    /// @param[in] viewportSize ビューポートの寸法。
    /// @param[in] camera 投影に使うカメラ。
    void DrawRampPreview(const ImVec2& viewportMin, const ImVec2& viewportSize, const renderer::Camera& camera) const;

private:
    TerrainToolState& m_state;                              ///< 共有状態 (ブラシ・当たり)。
    TerrainSculptOp   m_selected = TerrainSculptOp::Raise;  ///< パネルで選んだ種別。修飾キーを離したときに元のブラシへ戻すために保持する。
    TerrainSculptOp   m_effective = TerrainSculptOp::Raise; ///< 修飾キーで一時的に切り替わる実効種別。パネルへ視線を戻さず Shift / Ctrl で使える。
    bool              m_ramp = false;                       ///< Ramp を選んでいるか。種別とは別に保持するサブモード。
    bool              m_rampDragging = false;               ///< Ramp の線分をドラッグ中か。
    math::Vector3     m_rampStartWorld;                     ///< Ramp の始点 (ワールド座標)。
    math::Vector3     m_rampEndWorld;                       ///< Ramp の終点 (ワールド座標)。
    float             m_flattenTarget = 0.0f;               ///< Flatten の基準高さ (ローカル Y [m])。
    bool              m_flattenLocked = false;              ///< 基準高さをストローク開始時に固定済みか。
};

} // namespace fbzz::editor
