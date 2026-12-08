/// @file    Vector4.hpp
/// @brief   4次元ベクトル (同次座標・RGBA色・シェーダー定数)。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Math/Api.hpp>

#include "Vector3.hpp"

namespace fbzz::math {

struct Vector4 {
    float x = 0.0f; ///< 同次座標の X 成分、または色の赤成分。
    float y = 0.0f; ///< 同次座標の Y 成分、または色の緑成分。
    float z = 0.0f; ///< 同次座標の Z 成分、または色の青成分。
    float w = 0.0f; ///< 同次座標の尺度成分、または色の不透明度。

    constexpr Vector4() = default;
    /// @param[in] x X 成分または赤。
    /// @param[in] y Y 成分または緑。
    /// @param[in] z Z 成分または青。
    /// @param[in] w W 成分または不透明度。
    constexpr Vector4(float x, float y, float z, float w) : x(x), y(y), z(z), w(w) {}
    /// @param[in] v x, y, z に入れる 3 成分。
    /// @param[in] w W 成分。
    constexpr Vector4(const Vector3& v, float w) : x(v.x), y(v.y), z(v.z), w(w) {}

    Vector4 operator+(const Vector4& rhs) const;
    Vector4 operator-(const Vector4& rhs) const;
    Vector4 operator*(float s)            const;
    bool    operator==(const Vector4& rhs) const;

    /// @brief ベクトルの長さを返す。
    float   Length()     const;
    /// @brief 4 成分を長さで割ったベクトルを返す。
    /// @note 長さがほぼ 0 なら契約違反を報告して ZERO を返す。
    FBZZ_MATH_API Vector4 Normalized() const;

    /// @brief x, y, z 成分だけを Vector3 として返す。w は捨てる。
    Vector3 XYZ() const;

    /// @brief t を制限せず外挿を許す。各成分の減算・乗算・加算順序を維持する。
    static Vector4 Lerp(const Vector4& a, const Vector4& b, float t);

    static const Vector4 ZERO; ///< 全成分が 0 のベクトル。
    static const Vector4 ONE; ///< 全成分が 1 のベクトル。
    static const Vector4 WHITE; ///< RGBA として解釈した不透明な白。
    static const Vector4 BLACK; ///< RGBA として解釈した不透明な黒。
    static const Vector4 RED; ///< RGBA として解釈した不透明な赤。
    static const Vector4 GREEN; ///< RGBA として解釈した不透明な緑。
    static const Vector4 BLUE; ///< RGBA として解釈した不透明な青。
};

inline const Vector4 Vector4::ZERO  = {0.0f, 0.0f, 0.0f, 0.0f};
inline const Vector4 Vector4::ONE   = {1.0f, 1.0f, 1.0f, 1.0f};
inline const Vector4 Vector4::WHITE = {1.0f, 1.0f, 1.0f, 1.0f};
inline const Vector4 Vector4::BLACK = {0.0f, 0.0f, 0.0f, 1.0f};
inline const Vector4 Vector4::RED   = {1.0f, 0.0f, 0.0f, 1.0f};
inline const Vector4 Vector4::GREEN = {0.0f, 1.0f, 0.0f, 1.0f};
inline const Vector4 Vector4::BLUE  = {0.0f, 0.0f, 1.0f, 1.0f};

/// @brief FBZZMath は DLL のため、.cpp に置くと呼び出しごとに DLL 境界を越えてインライン化されない。契約を報告しない小関数はヘッダーで定義する。
inline Vector4 Vector4::operator+(const Vector4& rhs) const { return {x + rhs.x, y + rhs.y, z + rhs.z, w + rhs.w}; }
inline Vector4 Vector4::operator-(const Vector4& rhs) const { return {x - rhs.x, y - rhs.y, z - rhs.z, w - rhs.w}; }
inline Vector4 Vector4::operator*(float s)            const { return {x * s, y * s, z * s, w * s}; }

inline bool Vector4::operator==(const Vector4& rhs) const {
    return NearlyEqual(x, rhs.x) && NearlyEqual(y, rhs.y)
        && NearlyEqual(z, rhs.z) && NearlyEqual(w, rhs.w);
}

inline float Vector4::Length() const {
    return std::sqrt(x * x + y * y + z * z + w * w);
}

inline Vector3 Vector4::XYZ() const { return {x, y, z}; }

inline Vector4 Vector4::Lerp(const Vector4& a, const Vector4& b, float t)
{
    return { a.x + (b.x - a.x) * t,
             a.y + (b.y - a.y) * t,
             a.z + (b.z - a.z) * t,
             a.w + (b.w - a.w) * t };
}

/// @brief 4 次元ベクトルの全成分が有限 (NaN でも無限大でもない) かを返す。
/// @param[in] value 調べるベクトル。
/// @return x・y・z・w がすべて有限なら true。1 つでも NaN または ±無限大なら false。
inline bool IsFinite(const Vector4& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y)
        && std::isfinite(value.z) && std::isfinite(value.w);
}

} ///< @note namespace fbzz::math
