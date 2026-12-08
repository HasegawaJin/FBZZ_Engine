/// @file    Easing.hpp
/// @brief   イージング曲線関数集。
/// @author  Hasegawa Jin
/// @date    2026-05-24
///
/// UI や演出の Tween で使う補間曲線をヘッダーオンリーで提供する。
/// 入力 t は基本的に 0.0f から 1.0f を想定する。
#pragma once
#include <cmath>

namespace fbzz::util {

struct Easing {
    static constexpr float PI = 3.14159265358979323846f; ///< 円周率。

    /// @name 線形
    /// @{
    static inline float Linear(float t) { return t; }
    /// @}

    /// @name Quad (2次)
    /// @{
    static inline float EaseInQuad   (float t) { return t * t; }
    static inline float EaseOutQuad  (float t) { return t * (2.0f - t); }
    static inline float EaseInOutQuad(float t) {
        return (t < 0.5f) ? 2.0f * t * t : -1.0f + (4.0f - 2.0f * t) * t;
    }
    /// @}

    /// @name Cubic (3次)
    /// @{
    static inline float EaseInCubic   (float t) { return t * t * t; }
    static inline float EaseOutCubic(float t)
    {
        float u = 1.0f - t;
        return 1.0f - u * u * u;
    }
    static inline float EaseInOutCubic(float t) {
        return (t < 0.5f) ? 4.0f * t * t * t
                           : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f;
    }
    /// @}

    /// @name 正弦
    /// @{
    static inline float EaseInSine   (float t) { return 1.0f - std::cos(t * HALF_PI); }
    static inline float EaseOutSine  (float t) { return std::sin(t * HALF_PI); }
    static inline float EaseInOutSine(float t) { return -(std::cos(PI * t) - 1.0f) * 0.5f; }
    /// @}

private:
    static constexpr float HALF_PI = PI * 0.5f; ///< 円周率の半分。
};

} // namespace fbzz::util
