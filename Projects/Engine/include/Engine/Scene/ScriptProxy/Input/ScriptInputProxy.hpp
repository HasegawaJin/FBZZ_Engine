/// @file    ScriptInputProxy.hpp
/// @brief   Script から入力状態を読むためのショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-01
#pragma once
#include <Engine/Api.hpp>

#include <cstdint>

namespace fbzz::input {
enum class KeyCode : uint32_t;
}

namespace fbzz::scene {

class Script;

struct ScriptInputProxy {
    Script* script = nullptr; ///< 入力操作で実行スコープを照合する、非所有の Script 参照。

    FBZZ_ENGINE_API bool GetKey(input::KeyCode key) const;
    FBZZ_ENGINE_API bool GetKeyDown(input::KeyCode key) const;
    FBZZ_ENGINE_API bool GetKeyUp(input::KeyCode key) const;


    /// @brief 振動。durationSeconds 経過で自動停止するため、停止呼び出しは不要。
    /// @param[in] pad -1 は「接続中の最初のパッド」を意味する。
    FBZZ_ENGINE_API void SetVibration(float lowFrequency, float highFrequency,
                      float durationSeconds, int pad = -1) const;
    FBZZ_ENGINE_API void StopVibration(int pad = -1) const;
};

} // namespace fbzz::scene
