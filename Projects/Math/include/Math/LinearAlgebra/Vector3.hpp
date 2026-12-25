/// @file    Vector3.hpp
/// @brief   3次元ベクトル (位置・方向・法線・RGB色)。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Math/Api.hpp>

#include "Math/Scalar/MathUtils.hpp"

namespace fbzz::math {

struct Vector3 {
    float x = 0.0f; ///< 座標または変位の X 成分。
    float y = 0.0f; ///< 座標または変位の Y 成分。
    float z = 0.0f; ///< 座標または変位の Z 成分。

    constexpr Vector3() = default;
    /// @param[in] x X 成分。
    /// @param[in] y Y 成分。
    /// @param[in] z Z 成分。
    constexpr Vector3(float x, float y, float z) : x(x), y(y), z(z) {}

    Vector3  operator+(const Vector3& rhs) const;
    Vector3  operator-(const Vector3& rhs) const;
    Vector3  operator*(float s)            const;
    Vector3  operator/(float s)            const;
    Vector3  operator-()                   const;
    Vector3& operator+=(const Vector3& rhs);
    Vector3& operator-=(const Vector3& rhs);
    bool     operator==(const Vector3& rhs) const;
    bool     operator!=(const Vector3& rhs) const;

    /// @brief ベクトルの長さを返す。
    float   Length()     const;
    /// @brief 長さの二乗。距離の大小だけを比べるときは、半径も二乗すると平方根を求めずに済む。
    float   LengthSq()   const;
    /// @brief 正規化したベクトルを返す。
    /// @pre 長さが 0 でないこと。
    /// @note 契約違反時は ZERO を返し、MathContract.hpp が発生位置つきで 1 度だけ報告する。
    Vector3 Normalized() const;
    /// @brief 正規化を試み、長さがほぼ 0 なら代わりの値を返す。
    /// @param[in] fallback 長さがほぼ 0 のときに使う値。この値は正規化せずそのまま返す。
    /// @note 接触法線・進行方向・視線ベクトルなど退化入力が正常系に含まれる箇所で使う。契約違反として報告しない。
    Vector3 NormalizedOr(const Vector3& fallback) const;

    /// @brief 内積。b が長さ 1 なら、a が b の方向へどれだけ進むかを符号付きで返す。
    static float   Dot(const Vector3& a, const Vector3& b);
    /// @brief 外積。両方に垂直なベクトルを返す。二つの辺を渡すと、その長さが三角形の面積の 2 倍になる。
    static Vector3 Cross(const Vector3& a, const Vector3& b);
    /// @brief 2 点を結ぶ直線上の位置を求める。
    /// @param[in] a t = 0 に対応する始点。
    /// @param[in] b t = 1 に対応する終点。a と同じ座標系を使う。
    /// @param[in] t a から b へ進む比率。0 未満または 1 超なら線分の外まで進む。
    static Vector3 Lerp(const Vector3& a, const Vector3& b, float t);

    static const Vector3 ZERO; ///< 全成分が 0 のベクトル。
    static const Vector3 ONE; ///< 全成分が 1 のベクトル。
    static const Vector3 UP; ///< 正の Y 軸を向く単位ベクトル。
    static const Vector3 RIGHT; ///< 正の X 軸を向く単位ベクトル。
    static const Vector3 FORWARD; ///< @note DirectX 左手系: +Z が画面奥方向 (OpenGL は -Z)。

private:
    /// @brief 長さ 0 のベクトルを正規化した契約違反を報告し、代わりの値を返す。
    /// @return ZERO。
    FBZZ_MATH_API static Vector3 NormalizeZeroLength();
};

inline const Vector3 Vector3::ZERO    = {0.0f, 0.0f, 0.0f};
inline const Vector3 Vector3::ONE     = {1.0f, 1.0f, 1.0f};
inline const Vector3 Vector3::UP      = {0.0f, 1.0f, 0.0f};
inline const Vector3 Vector3::RIGHT   = {1.0f, 0.0f, 0.0f};
inline const Vector3 Vector3::FORWARD = {0.0f, 0.0f, 1.0f};

/// @brief FBZZMath は DLL のため、.cpp に置くと呼び出しごとに DLL 境界を越えてインライン化されない。小関数はヘッダーで定義し、契約違反の報告だけを .cpp に置く。
inline Vector3 Vector3::operator+(const Vector3& rhs) const { return {x + rhs.x, y + rhs.y, z + rhs.z}; }
inline Vector3 Vector3::operator-(const Vector3& rhs) const { return {x - rhs.x, y - rhs.y, z - rhs.z}; }
inline Vector3 Vector3::operator*(float s)            const { return {x * s, y * s, z * s}; }
inline Vector3 Vector3::operator/(float s)            const { return {x / s, y / s, z / s}; }
inline Vector3 Vector3::operator-()                   const { return {-x, -y, -z}; }

inline Vector3& Vector3::operator+=(const Vector3& rhs) {
    x += rhs.x;
    y += rhs.y;
    z += rhs.z;
    return *this;
}

inline Vector3& Vector3::operator-=(const Vector3& rhs) {
    x -= rhs.x;
    y -= rhs.y;
    z -= rhs.z;
    return *this;
}

inline bool Vector3::operator==(const Vector3& rhs) const {
    return NearlyEqual(x, rhs.x) && NearlyEqual(y, rhs.y) && NearlyEqual(z, rhs.z);
}
inline bool Vector3::operator!=(const Vector3& rhs) const { return !(*this == rhs); }

inline float Vector3::LengthSq() const { return x * x + y * y + z * z; }
inline float Vector3::Length()   const { return std::sqrt(LengthSq()); }

inline Vector3 Vector3::Normalized() const {
    const float len = Length();
    if (NearlyZero(len)) {
        return NormalizeZeroLength();
    }
    return *this / len;
}

inline Vector3 Vector3::NormalizedOr(const Vector3& fallback) const {
    float len = Length();
    if (NearlyZero(len)) {
        return fallback;
    }
    return *this / len;
}

inline float Vector3::Dot(const Vector3& a, const Vector3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vector3 Vector3::Cross(const Vector3& a, const Vector3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline Vector3 Vector3::Lerp(const Vector3& a, const Vector3& b, float t) {
    return a + (b - a) * t;
}

/// @brief 2 点間の距離の二乗を返す。
/// @param[in] a 1 つ目の点。
/// @param[in] b 2 つ目の点。a と同じ座標系を使う。
/// @return a から b までの距離の二乗。距離の大小だけを比べるときは、平方根を求めずに済む。
inline float DistanceSq(const Vector3& a, const Vector3& b)
{
    return (a - b).LengthSq();
}

/// @brief 3 次元ベクトルの全成分が有限 (NaN でも無限大でもない) かを返す。
/// @param[in] value 調べるベクトル。
/// @return x・y・z がすべて有限なら true。1 つでも NaN または ±無限大なら false。
inline bool IsFinite(const Vector3& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

}
