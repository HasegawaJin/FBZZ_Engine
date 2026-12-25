/// @file    InstanceLodRules.hpp
/// @brief   配置物の LOD 選択規則。影の投影サイズ・画面高・植生のセル内順位から LOD 番号を決め、境目の近くで次の LOD と混ぜる割合を求める純粋な計算。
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

/// @brief 常駐球の画面上の高さを、ビューの高さに対する割合で返す。LOD の境目はこの値で判定する。
/// @param[in] view カメラの位置と射影倍率を持つビュー入力。
/// @param[in] bounds ワールド空間の常駐球。xyz は中心、w は半径 [m]。
/// @return 球の手前の面までの距離で求めた高さの割合。平行投影では距離によらない。
inline float LodScreenHeight(const InstanceView& view,const math::Vector4& bounds)
{
    const auto distance=view.metrics.w>0.5f ? 1.0f
        : (math::Vector3{bounds.x,bounds.y,bounds.z}-math::Vector3{view.cameraProjection.x,view.cameraProjection.y,view.cameraProjection.z}).Length();
    return 2*bounds.w*view.cameraProjection.w/view.metrics.x
        /(view.metrics.w>0.5f ? 1.0f : std::max(distance-bounds.w,view.metrics.y));
}

/// @brief LOD ごとの切り替え画面高を、添字で引ける配列にする。
inline std::array<float,4> LodScreenHeights(const InstanceView& view)
{
    return {view.heights.x,view.heights.y,view.heights.z,view.heights.w};
}

/// @brief CPU 側の可視判定で、画面上の高さから LOD 番号を選ぶ。
/// @param[in] view LOD 切り替えの閾値を持つビュー入力。
/// @param[in] height LodScreenHeight が返した高さの割合。
/// @return 選ばれた LOD 番号。どの閾値にも届かなければ最後の LOD。
inline uint32_t CpuLod(const InstanceView& view,float height)
{
    const auto heights=LodScreenHeights(view);
    for (uint32_t i=0;i<view.counts[1];++i) {
        if (height>=heights[i]) {
            return i;
        }
    }
    return view.counts[1]-1;
}

/// @brief 植生のセル内順位に応じた詳細度の上限を、選ばれた LOD へ適用する。
/// @param[in] view 植生の詳細度上限を vegetation に、使ってよい最も詳細な LOD を transition に持つビュー入力。
/// @param[in] lod 距離などから選ばれた LOD 番号。
/// @param[in] rank セル内での配置の順位。小さいほど詳細を許される。
/// @param[in] minimumLod 影の投影サイズから決まる、これより細かくしない LOD 番号。
inline uint32_t VegetationLod(const InstanceView& view,uint32_t lod,uint32_t rank,uint32_t minimumLod)
{
    const uint32_t last=view.counts[1]-1;
    const auto& limits=view.vegetation;
    lod=std::max(lod,std::min(std::max(minimumLod,static_cast<uint32_t>(view.transition.w)),last));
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

/// @brief 可視 ID の下位で配置スロットを表すビット数。1 セットの配置数の上限 1048576 と同じ。
constexpr uint32_t INSTANCE_SLOT_BITS=20;
/// @brief 可視 ID から配置スロットを取り出すマスク。
constexpr uint32_t INSTANCE_SLOT_MASK=(1u<<INSTANCE_SLOT_BITS)-1u;
/// @brief 画素を残す割合の段数。可視 ID の 20〜30 ビット目へ入る最大の値で、全画素を残すことを表す。
constexpr uint32_t INSTANCE_FULL_COVERAGE=(1u<<(31u-INSTANCE_SLOT_BITS))-1u;
/// @brief 相手の LOD が残した画素の、残りの側だけを描くことを表すビット。
constexpr uint32_t INSTANCE_COMPLEMENT_BIT=1u<<31u;

/// @brief 配置スロットと、LOD を混ぜる途中の画素の残し方を、1 つの可視 ID へ詰める。
/// @param[in] slot 配置スロット。INSTANCE_SLOT_MASK 以下。
/// @param[in] coverage 詳細な側の LOD が残す画素の割合 [1 / INSTANCE_FULL_COVERAGE]。0 は混ぜずに全画素を描く。
/// @param[in] complement 真なら、詳細な側が残さなかった画素だけを描く。粗い側の LOD に使う。
/// @note LAYOUT: Assets/Shaders/Common/VisibleInstanceId.hlsli と一致させること。
constexpr uint32_t PackVisibleInstance(uint32_t slot,uint32_t coverage,bool complement)
{
    return slot | (coverage<<INSTANCE_SLOT_BITS) | (complement ? INSTANCE_COMPLEMENT_BIT : 0u);
}

/// @brief 可視 ID から配置スロットを取り出す。
constexpr uint32_t VisibleInstanceSlot(uint32_t visible) { return visible & INSTANCE_SLOT_MASK; }

/// @brief 可視 ID から、LodDither.hlsli の ApplyLodDither へ渡す値を取り出す。
/// @return 0 は全画素を描く。正は詳細な側で残す割合、負は粗い側で、相手が残した割合の符号を反転した値。
constexpr float VisibleInstanceFade(uint32_t visible)
{
    const float coverage=static_cast<float>((visible>>INSTANCE_SLOT_BITS) & INSTANCE_FULL_COVERAGE)
        /static_cast<float>(INSTANCE_FULL_COVERAGE);
    return (visible & INSTANCE_COMPLEMENT_BIT)!=0 ? -coverage : coverage;
}

/// @brief 選んだ LOD を、どれだけの画素で描くか。
struct InstanceLodTransition {
    uint32_t coverage=INSTANCE_FULL_COVERAGE; ///< 選んだ LOD が残す画素の割合 [1 / INSTANCE_FULL_COVERAGE]。0 なら選んだ LOD は描かない。
    bool blendsNext=false; ///< 残りの画素を 1 段粗い LOD が埋めるか。偽で coverage が足りなければ、描画距離の端で消える途中。
};

/// @brief 0 から 1 へ滑らかに変わる値を、画素を残す割合の段数で返す。
/// @param[in] low 割合が 0 になる値。
/// @param[in] high 割合が 1 になる値。low より大きいこと。
/// @param[in] value 割合を求める値。
inline uint32_t SmoothCoverage(float low,float high,float value)
{
    const float t=std::clamp((value-low)/(high-low),0.0f,1.0f);
    return static_cast<uint32_t>(t*t*(3.0f-2.0f*t)*static_cast<float>(INSTANCE_FULL_COVERAGE)+0.5f);
}

/// @brief 境目の近くと描画距離の端で、選んだ LOD が残す画素の割合を求める。
/// @param[in] view 混ぜ始める倍率と、消え始める距離・消え切る距離を transition に持つビュー入力。
/// @param[in] lod VegetationLod まで適用した LOD 番号。
/// @param[in] height LodScreenHeight が返した高さの割合。
/// @param[in] edgeDistance カリング距離と同じ測り方で求めた、境界球の手前の面までの距離 [m]。
/// @return 混ぜない位置と、混ぜない設定では、全画素を残す。
/// @note 混ぜる範囲は境目の手前だけに取る。境目で割合が 0 になり、次の LOD だけになるので、LOD 番号が変わる瞬間に絵が変わらない。
/// @note 描画距離の端を境目より優先する。1 つの配置が残す画素の割合は 1 つしか持てず、突然消える方が目立つため。
/// @see https://docs.unity3d.com/Manual/lod/lod-transitions-lod-group.html Unity, Fade Transition Width.
inline InstanceLodTransition SelectLodTransition(const InstanceView& view,uint32_t lod,float height,float edgeDistance)
{
    InstanceLodTransition result;
    const float fadeStart=view.transition.y;
    const float fadeEnd=view.transition.z;
    if (fadeEnd>fadeStart && edgeDistance>fadeStart) {
        result.coverage=INSTANCE_FULL_COVERAGE-SmoothCoverage(fadeStart,fadeEnd,edgeDistance);
        return result;
    }
    if (view.transition.x<=1.0f || lod+1u>=view.counts[1]) {
        return result;
    }

    // 境目の手前の範囲が、もう 1 つ手前の境目を越えないようにする。越えると、LOD 番号が変わった直後に割合が跳ぶ。
    const auto heights=LodScreenHeights(view);
    float start=heights[lod]*view.transition.x;
    if (lod>0) {
        start=std::min(start,heights[lod-1u]);
    }
    if (start>heights[lod] && height<start) {
        result.coverage=SmoothCoverage(heights[lod],start,height);
        result.blendsNext=result.coverage<INSTANCE_FULL_COVERAGE;
    }
    return result;
}

} // namespace fbzz::renderer::instancing
