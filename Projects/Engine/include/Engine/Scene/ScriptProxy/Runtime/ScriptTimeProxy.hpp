/// @file    ScriptTimeProxy.hpp
/// @brief   Script から Time の値とタイムスケールを扱うショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-26
#pragma once
#include <Engine/Api.hpp>

#include <cstdint>

namespace fbzz::scene {

class Script;

/// @brief Script から Time の値とタイムスケールを扱うショートハンド。
struct ScriptTimeProxy {
    Script* script = nullptr; ///< 時刻操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief 直前のフレームからの経過時間を返す。
    /// @return 秒 [s]。
    FBZZ_ENGINE_API float DeltaTime() const;
    /// @note 固定ステップ 1 回ぶんの秒数。OnFixedUpdate() 内での積分にはこちらを使う。
    FBZZ_ENGINE_API float FixedDeltaTime() const;
};

} // namespace fbzz::scene
