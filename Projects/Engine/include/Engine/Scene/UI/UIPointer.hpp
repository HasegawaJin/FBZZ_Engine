/// @file    UIPointer.hpp
/// @brief   UI のヒット判定に使うポインター位置の差し替え口
/// @author  Hasegawa Jin
/// @date    2026-08-24

/// @note UIButton/UISlider の判定は Canvas 空間の座標 1 つと押下状態だけで決まるため、差し替え口を 1 つ用意すればウィジェット側を変えずにマウスとパッドを 1 本の経路へ寄せられる。
/// @note 常設グローバルではなく毎フレーム宣言にするのは、保持者が消えた後 (シーン遷移・Play 停止) に古い座標が残って UI が触れない/勝手に押される状態になるのを避けるため。途切れたら自動で OS のマウスへ戻る。
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector2.hpp>
#include <cstdint>

namespace fbzz::scene {

/// @brief UI のヒット判定に使うポインター位置の差し替え口。
class UIPointer {
public:
    /// @note このフレームの UI ポインターを宣言する。毎フレーム呼ぶこと。
    /// @param[in] canvasPosition Canvas 空間 (左上原点) の座標
    /// @param[in] pressed        押下中か (マウス左 / パッド A などを畳んだ結果)
    FBZZ_ENGINE_API static void Set(const math::Vector2& canvasPosition, bool pressed);

    /// @note 明示的に取り下げる。次のフレームから OS のマウスへ戻る。
    FBZZ_ENGINE_API static void Clear();

    /// @note 差し替えが生きているか。最後の Set から 1 フレームを過ぎると false になる。
    [[nodiscard]] FBZZ_ENGINE_API static bool IsActive();

    /// @brief 差し替えたポインター位置を返す。
    /// @return Canvas 空間の座標。
    [[nodiscard]] FBZZ_ENGINE_API static math::Vector2 Position();
    /// @brief 差し替えたポインターが押されているか返す。
    [[nodiscard]] FBZZ_ENGINE_API static bool Pressed();

private:
    FBZZ_ENGINE_API static math::Vector2 s_position; ///< 差し替えたポインターの位置。
    FBZZ_ENGINE_API static bool          s_pressed; ///< 差し替えたポインターが押されているか。
    FBZZ_ENGINE_API static uint64_t      s_frame; ///< 最後に Set したフレーム。0 = 未設定
};

} // namespace fbzz::scene
