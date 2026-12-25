/// @file    InstanceVisibility.hpp
/// @brief   配置物のビュー入力の組み立てと、配置元・区画の粗い可視判定 (視錐台・距離・影の LOD)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceResidentSet.hpp"
#include "InstanceShadowBatch.hpp"
#include "InstanceViewData.hpp"
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/Visibility/RenderVisibility.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <span>

namespace fbzz::renderer::instancing {
/// @brief 配置物 1 セットぶんの GPU カリング用ビュー入力を作る。
/// @param[in] visibility カメラ・画面サイズ・カリング設定・遮蔽の状態を読む部品の束。
/// @param[in] input 描画する配置セット。LOD の閾値と部品列を読む。
/// @param[in] frustum カメラまたはライトの視錐台。平面だけをビュー入力へ写す。
/// @param[in] shadow 影の描画か。影では小物カリングと CPU 遮蔽を無効にし、植生の影の詳細度上限を使う。LOD は混ぜず、input.shadowLod より詳細な LOD を使わない。
/// @note 影でないビューは、視錐台カリングが有効で判定ビューに錐台があるときだけ視錐台で判定する (counts[3])。錐台が無ければ frustum の平面は読まれない。
/// @return 視錐台・距離・LOD・植生の上限を詰めたビュー入力。
[[nodiscard]] InstanceView MakeInstanceView(const ViewVisibility& visibility,const RenderInstanceInput& input,
    const math::Frustum& frustum,bool shadow);

/// @brief 視錐台の 6 平面をビュー入力へ写す。
/// @param[in,out] view 平面を書き込むビュー入力。
/// @param[in] frustum 写す視錐台。
void SetFrustumPlanes(InstanceView& view,const math::Frustum& frustum);

/// @brief 影の投影サイズから LOD を選ぶ倍率を返す。
/// @param[in] light 影のビュー。方向光でテクセルの大きさが有効なときだけ倍率を持つ。
/// @param[in] vegetation 植生の配置セットか。
/// @return 倍率。LOD 制限を行わないときは 0。
[[nodiscard]] float ShadowLodScale(const InstanceShadowView& light,bool vegetation);

/// @brief 影のビューに合わせて、ビュー入力の影の LOD 倍率と植生の詳細度上限を設定する。
/// @param[in,out] view 設定するビュー入力。
/// @param[in] light 影のビュー。
/// @param[in] vegetation 植生の配置セットか。
void ConfigureShadowLod(InstanceView& view, const InstanceShadowView& light, bool vegetation);

/// @brief 配置元の最大の常駐球から、影として描いてよい最も詳細な LOD を返す。
/// @param[in] source 配置元。境界が有限でなければ制限しない。
/// @param[in] shadowLodScale 影の LOD 倍率。
/// @return 許される最小の LOD 番号。配置元全体が影を落とさなければ SHADOW_CASTER_CULLED。
[[nodiscard]] uint32_t SourceShadowMinimumLod(const InstanceSource& source,float shadowLodScale);

/// @brief 境界ボックスを、視錐台と描画距離で粗く判定する。
/// @param[in] lowBound ワールド空間の境界の最小点。
/// @param[in] highBound ワールド空間の境界の最大点。
/// @param[in] view 余白・距離上限・カメラ位置を持つビュー入力。
/// @param[in] frustum 判定に使う視錐台。
/// @return 視錐台の外なら FRUSTUM_CULLED、描画距離の外なら DISTANCE_CULLED、それ以外は VISIBLE。
[[nodiscard]] VisibilityResult BoundsVisibility(math::Vector3 lowBound,math::Vector3 highBound,const InstanceView& view,const math::Frustum& frustum);

/// @brief 配置元全体の境界を粗く判定する。境界が未確定か有限でなければ VISIBLE を返す。
[[nodiscard]] VisibilityResult SourceVisibility(const InstanceSource& source,const InstanceView& view,const math::Frustum& frustum);

/// @brief 植生の区画を、複数の視錐台のうちどれか 1 つでも見えるかで判定する。
/// @param[in] cell 判定する区画。
/// @param[in] view 余白・距離上限・カメラ位置を持つビュー入力。
/// @param[in] frusta 判定に使う視錐台の列。
/// @return どれかの視錐台で外れなければ、その結果。すべての視錐台の外なら FRUSTUM_CULLED。
[[nodiscard]] VisibilityResult CellVisibility(const VegetationCell& cell,const InstanceView& view,std::span<const math::Frustum> frusta);

/// @brief 植生の区画全体が CPU の遮蔽深度で隠れているか調べる。
/// @param[in] cell 判定する区画。
/// @param[in] boundsPadding 境界へ足す余白 [m]。
/// @param[in] occlusion CPU の遮蔽判定器。nullptr なら隠れていないとみなす。
[[nodiscard]] bool IsVegetationCellOccluded(const VegetationCell& cell, float boundsPadding, const OcclusionCuller* occlusion);

/// @brief 棄却された配置数を、棄却理由に対応する統計へ加算する。
/// @param[in] result 棄却理由。VISIBLE なら何もしない。
/// @param[in] count 棄却された配置数。
void CountRejected(RenderPassOutputs& out,VisibilityResult result,int count);
} // namespace fbzz::renderer::instancing
