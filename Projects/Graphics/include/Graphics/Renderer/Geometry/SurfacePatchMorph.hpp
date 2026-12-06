/// @file    SurfacePatchMorph.hpp
/// @brief   連続面の center-fan 格子を階層的に親レベルへ移す純粋な幾何 helper。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Renderer/Geometry/SurfacePatchLod.hpp>
#include <cstdint>
#include <span>

namespace fbzz::renderer {

inline constexpr uint8_t SURFACE_MORPH_AXIS_X = 1u << 0;
inline constexpr uint8_t SURFACE_MORPH_AXIS_Z = 1u << 1;
inline constexpr uint8_t SURFACE_MORPH_AXIS_BOTH = SURFACE_MORPH_AXIS_X | SURFACE_MORPH_AXIS_Z;

/// @brief center-fan の三角形内を線形補間し、親格子上の連続座標を返す。
/// @param[in] gridCoordinate 親へ移す現在レベルの絶対格子座標。
/// @param[in] axisMask 位置を移す軸。far strip は接線軸だけを指定する。
/// @return 無効な座標または軸なら false。out は未変更。
/// @note 軸両方では子 center-fan の各三角形が親 center-fan と一致する。片軸では far strip の接線だけを縮約する。
/// @see https://developer.nvidia.com/gpugems/gpugems2/part-i-geometric-complexity/chapter-2-terrain-rendering-using-gpu-based-geometry GPU Gems 2, 2.3.2 shared grid footprints.
[[nodiscard]] FBZZ_GRAPHICS_API bool EvaluateSurfacePatchParentMap(math::Vector2 gridCoordinate, uint8_t axisMask,
    math::Vector2& out);

/// @brief 親パッチを採用できる密度で親へ 1 に達する連続モーフ係数を求める。
/// @param[in] worldPosition 元格子頂点の world 位置。
/// @param[in] parentCellSize 次の親レベルに対応する各軸の world セル幅。
/// @return 無効な metric なら false。outAlpha は未変更。
/// @note Near 解像度制約は nearDistance からその 2 倍の距離まで smoothstep で連続的に消える。
/// @see https://developer.nvidia.com/gpugems/gpugems2/part-i-geometric-complexity/chapter-2-terrain-rendering-using-gpu-based-geometry GPU Gems 2, 2.3.2 view-dependent level selection.
[[nodiscard]] FBZZ_GRAPHICS_API bool ComputeSurfacePatchMorphAlpha(math::Vector3 worldPosition,
    math::Vector2 parentCellSize, const SurfacePatchLodSettings& settings,
    const SurfacePatchView& view, float& outAlpha);

}
