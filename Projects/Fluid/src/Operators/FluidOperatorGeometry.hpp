/// @file    FluidOperatorGeometry.hpp
/// @brief   発生源と障害物で共有する幾何計算。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <cmath>

namespace fbzz::fluid::operator_geometry_detail {

/// @note CPU と FluidGpuCommon.hlsli で積和の順序を揃える。

inline constexpr float FLUID_PI = 3.14159265358979323846f;
/// @note これより短い向きは «長さ 0» として既定の向きへ倒す。
inline constexpr float MIN_DIRECTION_LENGTH_SQUARED = 1.0e-12f;

/// @brief 3 成分の内積を x, y, z の順に足して返す。
/// @param[in] left 左辺のベクトル。
/// @param[in] right 右辺のベクトル。
[[nodiscard]] inline float ScalarDot(const math::Vector3& left, const math::Vector3& right)
{
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

/// @brief 正規化したベクトルを返す。長さの二乗が MIN_DIRECTION_LENGTH_SQUARED 未満なら fallback を返す。
/// @param[in] vector 正規化するベクトル。
/// @param[in] fallback 長さがほぼ 0 のときに返す向き。
[[nodiscard]] inline math::Vector3 NormalizeOr(const math::Vector3& vector, const math::Vector3& fallback)
{
    const float lengthSq = ScalarDot(vector, vector);
    if (lengthSq < MIN_DIRECTION_LENGTH_SQUARED) {
        return fallback;
    }
    return vector * (1.0f / std::sqrt(lengthSq));
}

/// @note 芯の線分 center ± axis × half と、その周りの肉の半径。
struct SegmentFrame {
    math::Vector3 axis{ 0.0f, 1.0f, 0.0f }; ///< 形状中心から線分の正方向を向く単位ベクトル。
    float radius = 0.0f; ///< 線分から境界までの半径。
    float halfLength = 0.0f; ///< 線分中心から端点までの距離。
};

/// @note z = center.z の断面を測るための面内の枠。α = 面内の軸方向、β = それに直交する向き。
/// @note 軸を a、その面内成分の長さを s、奥行き成分を k = |a.z| (s² + k² = 1) とすると、断面の点 α a∥ + β a⊥ から
/// @note 芯への距離は «中ほど (|α s| <= H) なら √(α²k² + β²)»、«端を過ぎたら √((|α| − H s)² + β² + H²k²)»。
/// @note 傾いた棒を平面で切ると細い楕円になり、寝かせれば «2D のカプセル» になる — その両方をこの式が持つ。
struct FlatSegment {
    math::Vector3 along{ 1.0f, 0.0f, 0.0f }; ///< 投影面内で線分に平行な単位ベクトル。
    math::Vector3 across{ 0.0f, 1.0f, 0.0f }; ///< 投影面内で線分と直交する単位ベクトル。
    float planar = 0.0f; ///< 線分軸のうち投影面に平行な成分の長さ。
    float depth = 1.0f; ///< 線分軸のうち投影面に垂直な成分の大きさ。
    float extent = 0.0f;   ///< @note |α| の上限 (断面の端)
};

/// @note 面内で解けない大きさ。s か k が 0 のとき «その向きには切れない» ことを表す。
inline constexpr float UNBOUNDED_SECTION_EXTENT = 1.0e9f;

/// @brief axis に直交する 2 本の単位ベクトルを求める。
/// @param[in] axis 単位ベクトルの軸。
/// @param[out] outFirstBasis axis に直交する単位ベクトル。
/// @param[out] outSecondBasis axis と outFirstBasis の両方に直交するベクトル。
void OrthonormalBasis(const math::Vector3& axis, math::Vector3& outFirstBasis, math::Vector3& outSecondBasis);
/// @brief 向きと大きさから、芯の線分とその半径を持つ SegmentFrame を作る。
/// @param[in] direction 線分の向き。長さがほぼ 0 なら +Y。
/// @param[in] size x = 半径、y = 線分の半分の長さ。
/// @param[in] minimumSize 半径・半長の下限（セル幅など）。
SegmentFrame MakeSegmentFrame(const math::Vector3& direction, const math::Vector3& size, float minimumSize);
/// @brief SegmentFrame を z 一定の断面で切ったときの面内の枠を求める。
/// @param[in] frame 切り出す線分。
/// @param[in] capped true なら端が平らな円柱、false なら半球付きのカプセル。
FlatSegment MakeFlatSegment(const SegmentFrame& frame, bool capped);
/// @brief 断面の α 位置で、断面内の β 方向の半幅を求める。
/// @param[in] frame 切り出す線分。
/// @param[in] flat MakeFlatSegment が返した断面の枠。
/// @param[in] capped MakeFlatSegment に渡した値と同じ形の指定。
/// @param[in] alpha 断面内で線分に平行な向きの位置。
/// @return 半幅。形の外なら 0。
[[nodiscard]] float FlatSegmentHalfWidth(const SegmentFrame& frame, const FlatSegment& flat, bool capped, float alpha);

} // namespace fbzz::fluid::operator_geometry_detail
