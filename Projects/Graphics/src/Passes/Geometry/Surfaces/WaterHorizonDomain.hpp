/// @file    WaterHorizonDomain.hpp
/// @brief   Horizon の水面が覆う local XZ 範囲と、その範囲を覆う四分木パッチ領域の解決 (水面描画・水中アトラスの共有)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Renderer/Geometry/SurfacePatchLod.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
namespace fbzz::renderer {
/// @brief 描画が必要な local XZ 矩形を、世界の格子を保つ 2 のべき乗の四分木起点へ丸めて覆う。
/// @param[in] minimum 覆うべき local XZ 矩形の下端。
/// @param[in] maximum 覆うべき local XZ 矩形の上端。
/// @param[in] axisScale 水面のワールド行列の X・Z 軸の長さ。
/// @param[in,out] surface 丸めた矩形を localMin / localMax へ書き込む水面。
/// @param[out] domain 丸めた矩形 (x, y, 幅, 奥行き)。成功時だけ書き込む。
/// @return 丸めた矩形が有限で、元の矩形を全体で覆うなら true。
/// @note 四分木の起点は 1/4 ルートタイル単位で動く。細かい LOD のワールド格子はこれで保たれる。
/// @see https://developer.nvidia.com/gpugems/gpugems2/part-i-geometric-complexity/chapter-2-terrain-rendering-using-gpu-based-geometry GPU Gems 2, Chapter 2, regular nested grids.
[[nodiscard]] bool ResolveHorizonPatchDomain(math::Vector2 minimum, math::Vector2 maximum,
    math::Vector2 axisScale, SurfacePatchSurface& surface, math::Vector4& domain);
}
