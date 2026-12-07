/// @file    Plane.cpp
/// @brief   平面演算実装。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#include "Math/Geometry/Plane.hpp"
#include "Math/Scalar/MathUtils.hpp"

namespace fbzz::math {

Plane Plane::Normalized() const
{
    float len = normal.Length();
    if (NearlyZero(len)) {
        return *this;
    }
    // 平面を表す式全体を法線の長さで割ると、同じ平面のまま式の値を実距離として読める。
    float invLen = 1.0f / len;
    return { normal * invLen, distance * invLen };
}

Plane Plane::FromNormalAndPoint(const Vector3& normal, const Vector3& point)
{
    Vector3 nn = normal.Normalized();
    return { nn, -Vector3::Dot(nn, point) };
}

} /// @note namespace fbzz::math
