/// @file    WaterVertex.hpp
/// @brief   水面メッシュの頂点 (Water.hlsl の頂点入力と一致するレイアウト)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 水面クラスターの生成 (RHI の StaticClusterLod) が読む頂点なので RHI に置く。定数バッファ側 (WaterConstantsCB) は Frame からこれを include する。
#pragma once
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::renderer {

/// @note WaterVertex — Assets/Shaders/Water/Water.hlsl の WaterVSInput と一致する頂点。
struct WaterVertex {
    math::Vector3 position;  ///< 頂点位置 (ローカル空間 [m])。
    math::Vector2 uv;  ///< テクスチャ座標。
    /// @note x=スプラインの水深 [m]、yz=ワールド XZ 流速 [m/s]、w=スプライン頂点なら 1。
    math::Vector4 splineData{};
    /// @note 三角形のプロファイル添字 3 個を詰めた値を 2 組と、頂点番号に 1 を足した値、供給元の重みを保持する。
    math::Vector4 zoneMaterial{};
    math::Vector2 riverTravelTimes{}; ///< 基本波と短波帯の符号付き伝播時間 [s]。
};
static_assert(sizeof(WaterVertex) == 60, "WaterVertex size mismatch");

} // namespace fbzz::renderer
