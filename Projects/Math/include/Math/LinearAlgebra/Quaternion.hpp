/// @file    Quaternion.hpp
/// @brief   クォータニオン回転 (ジンバルロック回避・Slerp補間)。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Math/Api.hpp>

#include "Vector3.hpp"

namespace fbzz::math {

/// @note Quaternion.cpp が Matrix4.hpp を include するための前方宣言。
struct Matrix4;

struct Quaternion {
    float x = 0.0f; ///< クォータニオンのベクトル部の X 成分。
    float y = 0.0f; ///< クォータニオンのベクトル部の Y 成分。
    float z = 0.0f; ///< クォータニオンのベクトル部の Z 成分。
    float w = 1.0f; ///< クォータニオンのスカラー部。

    constexpr Quaternion() = default;
    /// @param[in] x ベクトル部の X 成分。
    /// @param[in] y ベクトル部の Y 成分。
    /// @param[in] z ベクトル部の Z 成分。
    /// @param[in] w スカラー部。
    constexpr Quaternion(float x, float y, float z, float w) : x(x), y(y), z(z), w(w) {}

    /// @brief 回転なしを表す単位クォータニオン (0, 0, 0, 1) を返す。
    static Quaternion Identity();
    /// @brief 軸まわりの回転を表すクォータニオンを返す。
    /// @param[in] axis 回転軸。長さ 0 でないこと（内部で正規化する）。
    /// @param[in] angleRad 回転角（ラジアン）。
    FBZZ_MATH_API static Quaternion FromAxisAngle(const Vector3& axis, float angleRad);
    /// @brief オイラー角から回転を求める。
    /// @note 内因回転は Yaw → Pitch → Roll (Qy * Qx * Qz)。
    /// @param[in] eulerRad X = ピッチ、Y = ヨー、Z = ロール（ラジアン）。
    FBZZ_MATH_API static Quaternion FromEuler(const Vector3& eulerRad);
    /// @brief forward を前方、up を上方向の目安とする回転を求める。
    /// @note forward がほぼゼロなら単位回転。up が forward とほぼ平行なら RIGHT、次に FORWARD を代替軸に試す。
    /// @param[in] forward 向けたい前方ベクトル。
    /// @param[in] up 上方向の目安。
    FBZZ_MATH_API static Quaternion LookRotation(const Vector3& forward, const Vector3& up = Vector3::UP);
    /// @brief 回転行列からクォータニオンを抽出する。
    /// @param[in] matrix 各列に回転後の基底を持つ行列。左上 3×3 を使う。
    /// @pre 左上 3x3 はスケールを含まない回転で、各列が回転後の基底ベクトル。
    FBZZ_MATH_API static Quaternion FromMatrix4(const Matrix4& matrix);

    Quaternion  operator*(const Quaternion& rhs) const;
    /// @brief ベクトルにこのクォータニオンの回転を適用する。
    /// @param[in] v 回転するベクトル。
    /// @pre このクォータニオンは単位長であること。
    Vector3     operator*(const Vector3& v)      const;
    /// @brief 右辺の回転を先に適用する合成回転で自身を置き換える。
    /// @param[in] rhs 現在の回転に先立って適用する回転。
    /// @return 合成後の自身への参照。
    Quaternion& operator*=(const Quaternion& rhs);
    bool        operator==(const Quaternion& rhs) const;

    /// @brief 4 成分のユークリッド長を返す。
    float      Length()     const;
    /// @brief 単位長にしたクォータニオンを返す。
    /// @note 長さがほぼ 0 なら契約違反を報告して単位クォータニオンを返す。
    Quaternion Normalized() const;
    /// @brief 共役 (ベクトル部の符号反転) を返す。単位クォータニオンでは逆回転になる。
    Quaternion Conjugate()  const;
    /// @brief 逆回転を返す。単位長でなくても使える。
    /// @note ほぼ 0 のクォータニオンは契約違反を報告して単位クォータニオンを返す。
    FBZZ_MATH_API Quaternion Inverse()    const;

    /// @brief NLerp (正規化線形補間)。
    /// @note 等角速度ではないが Slerp より軽量。短弧補間には Slerp を使う。
    /// @param[in] a t = 0 に対応する回転。
    /// @param[in] b t = 1 に対応する回転。
    /// @param[in] t 補間の割合。
    FBZZ_MATH_API static Quaternion Lerp(const Quaternion& a, const Quaternion& b, float t);
    /// @brief 球面線形補間。a から b へ一定の角速度で短い側の弧をたどる。
    /// @param[in] a t = 0 に対応する回転。
    /// @param[in] b t = 1 に対応する回転。
    /// @param[in] t 補間の割合。
    /// @note ほぼ同じ向きの場合は数値が不安定になるため Lerp に切り替える。
    /// @see https://en.wikipedia.org/wiki/Slerp Slerp
    FBZZ_MATH_API static Quaternion Slerp(const Quaternion& a, const Quaternion& b, float t);
    /// @brief 4 成分の内積を返す。単位クォータニオンでは、2 つの回転の近さ（1 で同じ向き）を表す。
    static float      Dot(const Quaternion& a, const Quaternion& b);

private:
    /// @brief 長さ 0 のクォータニオンを正規化した契約違反を報告し、代わりの値を返す。
    /// @return 単位クォータニオン。
    FBZZ_MATH_API static Quaternion NormalizeZeroLength();
};

/// @note FBZZMath は DLL のため、.cpp に置くと呼び出しごとに DLL 境界を越えてインライン化されない。小関数はヘッダーで定義し、契約違反の報告だけを .cpp に置く。
inline Quaternion Quaternion::Identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }

inline Quaternion Quaternion::operator*(const Quaternion& rhs) const {
    return {
        w * rhs.x + x * rhs.w + y * rhs.z - z * rhs.y,
        w * rhs.y - x * rhs.z + y * rhs.w + z * rhs.x,
        w * rhs.z + x * rhs.y - y * rhs.x + z * rhs.w,
        w * rhs.w - x * rhs.x - y * rhs.y - z * rhs.z
    };
}

inline Vector3 Quaternion::operator*(const Vector3& v) const {
    // q*v*q^-1 を v + 2w(q×v) + 2(q×(q×v)) に展開し、四元数をそのまま掛けるより乗算を減らす。
    Vector3 qv  = {x, y, z};
    Vector3 t   = Vector3::Cross(qv, v) * 2.0f;
    return v + t * w + Vector3::Cross(qv, t);
}

inline Quaternion& Quaternion::operator*=(const Quaternion& rhs) {
    *this = *this * rhs;
    return *this;
}

inline bool Quaternion::operator==(const Quaternion& rhs) const {
    return NearlyEqual(x, rhs.x) && NearlyEqual(y, rhs.y)
        && NearlyEqual(z, rhs.z) && NearlyEqual(w, rhs.w);
}

inline float Quaternion::Length() const {
    return std::sqrt(x * x + y * y + z * z + w * w);
}

inline Quaternion Quaternion::Normalized() const {
    const float length = Length();
    if (NearlyZero(length)) {
        return NormalizeZeroLength();
    }
    const float inverseLength = 1.0f / length;
    return {x * inverseLength, y * inverseLength, z * inverseLength, w * inverseLength};
}

inline Quaternion Quaternion::Conjugate() const { return {-x, -y, -z, w}; }

inline float Quaternion::Dot(const Quaternion& a, const Quaternion& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

/// @brief クォータニオンの全成分が有限 (NaN でも無限大でもない) かを返す。
/// @param[in] value 調べるクォータニオン。
/// @return x・y・z・w がすべて有限なら true。1 つでも NaN または ±無限大なら false。
inline bool IsFinite(const Quaternion& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y)
        && std::isfinite(value.z) && std::isfinite(value.w);
}

}
