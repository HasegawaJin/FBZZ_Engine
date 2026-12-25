/// @file    InstanceVisibility.cpp
/// @brief   配置物のビュー入力の組み立てと、配置元・区画の粗い可視判定の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceVisibility.hpp"
#include "InstanceLodRules.hpp"
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fbzz::renderer::instancing {
void SetFrustumPlanes(InstanceView& view,const math::Frustum& frustum)
{
    // 視錐台の 6 つの平面 (法線と平面定数) を、GPU へ渡すビュー入力へ写す。
    for (size_t i=0;i<view.planes.size();++i) {
        const auto& plane=frustum.GetPlane(static_cast<int>(i));
        view.planes[i]={plane.normal.x,plane.normal.y,plane.normal.z,plane.distance};
    }
}
float ShadowLodScale(const InstanceShadowView& light,bool vegetation)
{
    // 影の投影サイズから LOD を選ぶための倍率を返す関数。方向光の植生で、詳細を保たない設定のとき、影のテクセル (影テクスチャの 1 画素) の世界での大きさの逆数に比例する値。条件を満たさなければ 0 (LOD の制限をしない)。
    constexpr float SHADOW_LOD_TEXEL_SCALE=0.5f;
    return vegetation && light.directional && !light.preserveVegetationDetail
        && std::isfinite(light.texelWorldSize) && light.texelWorldSize>0.0f
        ? SHADOW_LOD_TEXEL_SCALE/light.texelWorldSize : 0.0f;
}
void ConfigureShadowLod(InstanceView& view, const InstanceShadowView& light, bool vegetation)
{
    // 影のビュー入力に、LOD の倍率を設定する。詳細を保つ設定なら、植生の影の詳細度の上限は無効 (0) にする。
    if (light.preserveVegetationDetail) {
        view.vegetation[2] = 0;
    }
    view.forward.w=ShadowLodScale(light,vegetation);
}
uint32_t SourceShadowMinimumLod(const InstanceSource& source,float shadowLodScale)
{
    // 配置元で最も大きい球から、影として描いてよい最小の LOD を返す。境界が有限でなければ制限しない (0)。
    return source.finiteBounds ? ShadowCasterMinimumLod(shadowLodScale,{0,0,0,source.maxActiveRadius}) : 0u;
}
InstanceView MakeInstanceView(const ViewVisibility& visibility,const RenderInstanceInput& input,const math::Frustum& frustum,bool shadow)
{
    // 配置物 1 セットのための、GPU カリング (と CPU の選別) が使うビュー入力を作る関数。カメラ・画面・距離・LOD・植生の設定をまとめて詰める。
    const Camera& camera=visibility.core.GetCamera();
    const RenderCullingState& culling=visibility.culling;
    const uint32_t height=visibility.core.Layout().height;
    InstanceView result;
    SetFrustumPlanes(result,frustum);
    // 縦方向の射影倍率 (画面の高さ [px] の半分に、射影行列の拡大率を掛けたもの)。物体が画面で何 px になるかを求めるのに使う。
    const float scale=std::abs(camera.GetProjectionMatrix().m[1][1])*static_cast<float>(std::max(height,1u))*0.5f;
    result.cameraProjection={camera.m_position.x,camera.m_position.y,camera.m_position.z,scale};
    // 描画距離の上限。レイヤーごとの設定があればそれ、無ければ全体の設定を使い、配置物自身の上限があれば、小さい方を使う。0 は無制限。
    float distance=culling.hasLayerCullDistances && culling.cullLayerDistances[input.layer]>0 ? culling.cullLayerDistances[input.layer] : culling.cullMaxDistance;
    if (input.maxDistance>0) {
        distance=distance>0 ? std::min(distance,input.maxDistance) : input.maxDistance;
    }
    // 画面の高さ、ニアクリップ (最低 0.001)、描画距離の上限、平行投影かどうかのフラグ。
    result.metrics={static_cast<float>(std::max(height,1u)),std::max(camera.m_near,0.001f),distance,
        GetProjectionModeTraits(camera.m_projection).shaderFlag};
    result.heights={input.lodHeights[0],input.lodHeights[1],input.lodHeights[2],input.lodHeights[3]};
    // 配置数・LOD 数・部品数・視錐台判定を行うかのフラグ。影のときは必ず光源の視錐台で判定する。
    // カメラのビューは判定ビューの錐台で判定し、錐台が無ければ (RenderCullingView の契約) 視錐台で落とさない。
    const bool frustumTest=shadow || (culling.frustumCullingEnabled && culling.cullingView.frustum.has_value());
    result.counts={static_cast<uint32_t>(input.data->placements.size()),input.lodCount,static_cast<uint32_t>(input.parts.size()),frustumTest ? 1u : 0u};
    result.firstParts.fill(UINT32_MAX);
    const auto forward = camera.GetForward();
    result.forward = {forward.x, forward.y, forward.z, 0};
    // カリング用の値。境界の余白、小物カリングの閾値 (影では使わない)、距離を測る方法、CPU の遮蔽データが有効か (影では使わない)。
    result.culling={std::max(culling.cullingBoundsPadding,0.0f),shadow ? 0.0f : culling.smallObjectScreenHeight,culling.cullDistanceSpherical ? 0.0f : 1.0f,
        !shadow && IsViewOcclusionCurrent(visibility) ? 1.0f : 0.0f};
    // 植生の予算が有効なときは、区画あたりの詳細度の上限を設定する。影なら影の上限、通常なら描画と近距離の上限を使う。
    if (input.vegetationBudget.enabled) {
        const auto& budget=input.vegetationBudget;
        result.vegetation=shadow ? std::array{0u,0u,budget.shadowDetailPerCell,0u}
            : std::array{budget.drawDetailPerCell,budget.nearDetailPerCell,0u,0u};
    }
    // 画面では、境目の手前から次の LOD を混ぜ、描画距離の端でも徐々に消す。影は混ぜず、使ってよい最も詳細な LOD だけを決める。
    // 影に 2 つの LOD を描くと、混ぜる割合がカメラの移動で毎フレーム変わり、固定した影の使い回し (StaticInstanceShadow) が効かなくなる。
    constexpr float DISTANCE_FADE_START=0.85f;
    if (shadow) {
        result.transition.w=static_cast<float>(input.shadowLod);
    } else if (input.lodBlend>1.0f) {
        result.transition={input.lodBlend,distance*DISTANCE_FADE_START,distance,0.0f};
    }
    // LOD ごとに、最初の部品の番号を記録する。
    for (uint32_t i=0;i<input.parts.size();++i) {
        if (result.firstParts[input.parts[i].lod]==UINT32_MAX) {
            result.firstParts[input.parts[i].lod]=i;
        }
    }
    return result;
}
/// @note Partial edits only expand the cached union; retaining old extents cannot hide a live placement.
/// @see Docs/design/instanced-mesh.md
VisibilityResult BoundsVisibility(math::Vector3 lowBound,math::Vector3 highBound,const InstanceView& view,const math::Frustum& frustum)
{
    // 境界の箱が、視錐台と描画距離の外にあるかを判定する関数。視錐台の外なら FRUSTUM_CULLED、距離の外なら DISTANCE_CULLED、それ以外は VISIBLE を返す。
    // 箱の中心と、余白を足した半分の大きさ。
    const auto center=lowBound*0.5f+highBound*0.5f;
    const float padding=view.culling.x;
    const auto extents=(highBound-lowBound)*0.5f+math::Vector3{padding,padding,padding};
    // 値が有限でなければ、判定できないので、見える (VISIBLE) ものとして扱う。
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)
        || !std::isfinite(extents.x) || !std::isfinite(extents.y) || !std::isfinite(extents.z)) {
        return VisibilityResult::VISIBLE;
    }
    if (view.counts[3] && !frustum.IntersectsAABB(center,extents)) {
        return VisibilityResult::FRUSTUM_CULLED;
    }
    if (view.metrics.z<=0) {
        return VisibilityResult::VISIBLE;
    }
    const math::Vector3 camera{view.cameraProjection.x,view.cameraProjection.y,view.cameraProjection.z};
    // 前方向への距離で測る設定では、箱の前方向への距離から、箱の広がりぶんを引いて、描画距離を超えるかを調べる。
    if (view.culling.z>0.5f) {
        const math::Vector3 forward{view.forward.x,view.forward.y,view.forward.z};
        const float reach=std::abs(forward.x)*extents.x+std::abs(forward.y)*extents.y+std::abs(forward.z)*extents.z;
        return math::Vector3::Dot(center-camera,forward)-reach>view.metrics.z
            ? VisibilityResult::DISTANCE_CULLED : VisibilityResult::VISIBLE;
    }
    // そうでなければ、カメラに最も近い箱の上の点までの直線距離で調べる。
    const auto low=center-extents,high=center+extents;
    const math::Vector3 nearest{std::clamp(camera.x,low.x,high.x),std::clamp(camera.y,low.y,high.y),std::clamp(camera.z,low.z,high.z)};
    return (nearest-camera).Length()>view.metrics.z ? VisibilityResult::DISTANCE_CULLED : VisibilityResult::VISIBLE;
}
VisibilityResult SourceVisibility(const InstanceSource& source,const InstanceView& view,const math::Frustum& frustum)
{
    // 配置元全体の境界を粗く判定する。境界が未確定か有限でないときは判定できないので、見える (VISIBLE) として扱う。
    return source.hasBounds && source.finiteBounds
        ? BoundsVisibility(source.boundsMin,source.boundsMax,view,frustum) : VisibilityResult::VISIBLE;
}

VisibilityResult CellVisibility(const VegetationCell& cell,const InstanceView& view,std::span<const math::Frustum> frusta)
{
    // 植生の区画を、複数の視錐台のどれか 1 つでも見えるかで判定する。すべての視錐台で外れたときだけ FRUSTUM_CULLED。
    for (const auto& frustum : frusta) {
        const auto visibility=BoundsVisibility(cell.low,cell.high,view,frustum);
        if (visibility!=VisibilityResult::FRUSTUM_CULLED) {
            return visibility;
        }
    }
    return VisibilityResult::FRUSTUM_CULLED;
}

bool IsVegetationCellOccluded(const VegetationCell& cell, float boundsPadding, const OcclusionCuller* occlusion)
{
    // 植生の区画全体が、CPU の遮蔽深度で隠れているかを調べる。遮蔽データが無ければ隠れていないものとして扱う。
    if (!occlusion) {
        return false;
    }

    // 個体の変形を含む区画全体が隠れた場合だけ、区画内の配置をまとめて除外する。
    const math::Vector3 padding{boundsPadding, boundsPadding, boundsPadding};
    return !occlusion->TestAabb(cell.low - padding, cell.high + padding);
}

void CountRejected(RenderPassOutputs& out,VisibilityResult result,int count)
{
    // 除外された配置の数を、除外の理由に応じた統計へ足す。
    switch (result) {
    case VisibilityResult::FRUSTUM_CULLED:
        out.stats.frustumCulled+=count;
        break;
    case VisibilityResult::DISTANCE_CULLED:
        out.stats.distanceCulled+=count;
        break;
    case VisibilityResult::SMALL_OBJECT_CULLED:
        out.stats.smallObjectCulled+=count;
        break;
    case VisibilityResult::VISIBLE:
        break;
    }
}
} // namespace fbzz::renderer::instancing
