/// @file    InstanceLodRules.hpp
/// @brief   配置物の LOD 選択規則。影の投影サイズ・画面高・植生のセル内順位から LOD 番号を決める純粋な計算。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceViewData.hpp"
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fbzz::renderer::instancing {
/// @brief ShadowCasterMinimumLod が、投影が小さすぎて影を描かないと判定したときに返す値。有効な LOD 番号 (0 から 3) の外。
constexpr uint32_t SHADOW_CASTER_CULLED=4;

/// @brief 影を落とす常駐球の投影サイズから、描いてよい最も詳細な LOD を返す。
/// @param[in] shadowLodScale 影の LOD 倍率。0 以下か有限でなければ影の LOD 制限を行わない。
/// @param[in] sphere ワールド空間の常駐球。xyz は中心、w は半径 [m]。
/// @return 許される最小の LOD 番号。描く必要がなければ SHADOW_CASTER_CULLED。
/// @note The resident sphere includes all mesh LODs and wind displacement; visibility padding does not change its footprint.
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine#improving-non-nanite-performance Epic, projected-size culling and mesh LOD.
inline uint32_t ShadowCasterMinimumLod(float shadowLodScale,const math::Vector4& sphere)
{
    if (!(shadowLodScale>0.0f) || !(sphere.w>0.0f) || !std::isfinite(sphere.w)
        || !std::isfinite(sphere.x) || !std::isfinite(sphere.y) || !std::isfinite(sphere.z)) {
        return 0;
    }
    const float diameter=(sphere.w*shadowLodScale)*4.0f;
    if (diameter<2.0f) {
        return SHADOW_CASTER_CULLED;
    }
    if (diameter<=8.0f) {
        return 3;
    }
    if (diameter<=40.0f) {
        return 2;
    }
    return diameter<=80.0f ? 1u : 0u;
}

/// @brief CPU 側の可視判定で、画面上の高さから LOD 番号を選ぶ。
/// @param[in] view LOD 切り替えの閾値とカメラの射影倍率を持つビュー入力。
/// @param[in] bounds ワールド空間の常駐球。xyz は中心、w は半径 [m]。
/// @return 選ばれた LOD 番号。どの閾値にも届かなければ最後の LOD。
inline uint32_t CpuLod(const InstanceView& view,const math::Vector4& bounds)
{
    const auto distance=view.metrics.w>0.5f ? 1.0f
        : (math::Vector3{bounds.x,bounds.y,bounds.z}-math::Vector3{view.cameraProjection.x,view.cameraProjection.y,view.cameraProjection.z}).Length();
    const float height=2*bounds.w*view.cameraProjection.w/view.metrics.x
        /(view.metrics.w>0.5f ? 1.0f : std::max(distance-bounds.w,view.metrics.y));
    const std::array<float,4> heights{view.heights.x,view.heights.y,view.heights.z,view.heights.w};
    for (uint32_t i=0;i<view.counts[1];++i) {
        if (height>=heights[i]) {
            return i;
        }
    }
    return view.counts[1]-1;
}

/// @brief 植生のセル内順位に応じた詳細度の上限を、選ばれた LOD へ適用する。
/// @param[in] view 植生の詳細度上限を vegetation に持つビュー入力。
/// @param[in] lod 距離などから選ばれた LOD 番号。
/// @param[in] rank セル内での配置の順位。小さいほど詳細を許される。
/// @param[in] minimumLod 影の投影サイズから決まる、これより細かくしない LOD 番号。
inline uint32_t VegetationLod(const InstanceView& view,uint32_t lod,uint32_t rank,uint32_t minimumLod)
{
    const uint32_t last=view.counts[1]-1;
    const auto& limits=view.vegetation;
    lod=std::max(lod,std::min(minimumLod,last));
    // LOD3 can be a distant billboard. Leave it to the projected-size test for shadow casters.
    if (limits[2]!=0 && rank>=limits[2]) {
        return std::max(lod,std::min(2u,last));
    }
    if (limits[0]!=0 && rank>=limits[0]) {
        return std::max(lod,std::min(2u,last));
    }
    if (limits[1]!=0 && rank>=limits[1]) {
        return std::max(lod,std::min(1u,last));
    }
    return lod;
}

} // namespace fbzz::renderer::instancing
