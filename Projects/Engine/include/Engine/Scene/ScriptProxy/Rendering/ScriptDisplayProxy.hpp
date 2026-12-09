/// @file    ScriptDisplayProxy.hpp
/// @brief   Script からモニターの解像度を問い合わせる。
/// @author  Hasegawa Jin
/// @date    2026-08-23

/// @note app は生死と実行モード、graphics は画質と明るさが担当。表示設定はここに集約する。
/// @see Docs/design/game-settings.md
#pragma once
#include <Engine/Api.hpp>

#include <cstdint>
#include <vector>

namespace fbzz::scene {

class Script;

/// @note Option の解像度ドロップダウン用。
struct DisplayResolution {
    uint32_t width  = 0; ///< この表示モードの解像度の幅 [px]。
    uint32_t height = 0; ///< この表示モードの解像度の高さ [px]。
};

/// @brief Script からモニターの解像度を問い合わせる。
struct ScriptDisplayProxy {
    Script* script = nullptr; ///< 画面操作で実行スコープを照合する、非所有の Script 参照。

    /// @name 解像度
    /// @{
    /// @note ウィンドウが載っているモニターの表示領域。
    [[nodiscard]] FBZZ_ENGINE_API DisplayResolution GetMonitorSize() const;
    /// @note モニターが対応する解像度を大きい順に返す。
    [[nodiscard]] FBZZ_ENGINE_API std::vector<DisplayResolution> EnumResolutions() const;
    /// @}
};

} // namespace fbzz::scene
