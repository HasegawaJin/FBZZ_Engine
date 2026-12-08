/// @file    Matrix3.hpp
/// @brief   3x3行列 (法線変換・回転抽出)。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Math/Api.hpp>

#include "Vector3.hpp"

namespace fbzz::math {

struct Matrix4;

struct Matrix3 {
    float m[3][3] = {}; ///< 行、列の順で参照する 3×3 の行列要素。

    constexpr Matrix3() = default;

    /// @brief 単位行列を返す。
    static Matrix3 Identity();
    /// @brief 転置行列を返す。
    static Matrix3 Transpose(const Matrix3& mat);
    /// @brief Matrix4 の左上 3x3 を取り出す。
    /// @note 非一様スケールを含む行列の法線変換には Matrix4::InverseTransposeAffine を使う。
    FBZZ_MATH_API static Matrix3 FromMatrix4(const Matrix4& mat);

    Matrix3 operator*(const Matrix3& rhs) const;
    Vector3 operator*(const Vector3& v)   const;
};

/// @note FBZZMath は DLL のため、.cpp に置くと呼び出しごとに DLL 境界を越えてインライン化されない。小関数はヘッダーで定義する。
inline Matrix3 Matrix3::Identity() {
    Matrix3 result;
    result.m[0][0] = 1.0f;
    result.m[1][1] = 1.0f;
    result.m[2][2] = 1.0f;
    return result;
}

inline Matrix3 Matrix3::Transpose(const Matrix3& mat) {
    Matrix3 result;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            result.m[row][column] = mat.m[column][row];
        }
    }
    return result;
}

inline Matrix3 Matrix3::operator*(const Matrix3& rhs) const {
    Matrix3 result;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            for (int k = 0; k < 3; ++k) {
                result.m[row][column] += m[row][k] * rhs.m[k][column];
            }
        }
    }
    return result;
}

inline Vector3 Matrix3::operator*(const Vector3& v) const {
    return {
        m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
        m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
        m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z
    };
}

}
