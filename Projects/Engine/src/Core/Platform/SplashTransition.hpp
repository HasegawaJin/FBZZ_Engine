/// @file    SplashTransition.hpp
/// @brief   起動表示の不透明度を実時間から求める。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <algorithm>

namespace fbzz::core::splash_detail {
/// @brief 起動からの秒数、フェード開始秒、長さから不透明度 [0, 1] を返す。
[[nodiscard]] constexpr float Opacity(float elapsed, float fadeStart, float duration)
{
    if (elapsed < fadeStart) {
        return 1.0f;
    }
    if (duration <= 0.0f) {
        return 0.0f;
    }
    return std::clamp(1.0f - (elapsed - fadeStart) / duration, 0.0f, 1.0f);
}
} // namespace fbzz::core::splash_detail
