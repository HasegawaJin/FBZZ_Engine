/// @file    ShadowCasterCollection.cpp
/// @brief   影 caster の収集 (静的・スキンドメッシュ) と、方向光のインスタンス描画順の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note カスケードと Spot / Point の可視判定は ShadowCasterVisibility.hpp。描画は ShadowCasterSubmission.cpp。
#include "ShadowCaster.hpp"
#include "ShadowCasterVisibility.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <vector>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>

namespace fbzz::renderer::shadow_detail {

ShadowCasterCollector::ShadowCasterCollector(const ShadowViewParts& view, uint32_t updateMask, const math::Matrix4& sortView,
    const spatial_detail::CandidateBatch* candidates, uint32_t bakedCascadeBit, uint32_t staticCascadeMask)
    : m_view(view)
    , m_updateMask(updateMask)
    , m_sortView(sortView)
    , m_candidates(candidates)
    , m_bakedCascadeBit(bakedCascadeBit)
    , m_staticCascadeMask(staticCascadeMask)
{
    // 収集器のコンストラクター。収集に必要な文脈 (コンテキスト・更新するカスケード・ソート用ビュー・候補・焼き済みカスケード) を保存するだけで、収集自体は Collect で行う。
    // カスケードは、方向光の影を距離ごとに分けた領域 (近い所は細かく、遠い所は粗く描く)。
}

void ShadowCasterCollector::CollectStatic(std::vector<ShadowCaster>& outCasters) const
{
    // 静的 (スキンしない) メッシュの影 caster を集める。焼き済みのカスケードがあれば、それを考慮して集める。
    Collect(outCasters, false, m_bakedCascadeBit);
}

void ShadowCasterCollector::CollectSkinned(std::vector<ShadowCaster>& outCasters) const
{
    // スキンメッシュ (骨で変形するメッシュ) の影 caster を集める。焼き済みカスケードの扱いは無い (0)。
    Collect(outCasters, true, 0);
}

namespace {

/// @brief 物体 1 つぶんで、メッシュ項目に共通する影の判定結果。
struct ObjectShadowInfo {
    uint32_t cascadeMask;   ///< この項目が映るカスケード (焼き済みを除いた後)。
    uint32_t punctualMask;  ///< 映る点光源・スポットライトのビット。
    float depthKey;         ///< 光源から見た奥行きのキー。
    WorldBounds bounds;     ///< 物体の境界球。
    bool hasBounds;         ///< bounds の半径が有効か。
};

/// @brief 物体のメッシュ項目 1 つから、影の描画 1 件ぶん (ShadowCaster) を組み立てる。
ShadowCaster MakeShadowCaster(const ShadowViewParts& view, const RenderObject& object, const auto& item,
    bool skinned, const ObjectShadowInfo& info, bool cacheDirectional)
{
    ShadowCaster caster;
    // スキンメッシュの項目の境界は、初期姿勢 (バインドポーズ) の大きさを表している。
    // 影を落とすかどうかの判定には、物体の現在の姿勢の境界だけを使う。
    /// @see Docs/design/gpu-skinning-demand.md directional / punctual shadow の現在姿勢契約。
    caster.cascadeMask = info.cascadeMask;
    caster.punctualMask = info.punctualMask;
    caster.depthKey = info.depthKey;
    caster.objectId = item.Geometry().objectIndex + 1;
    caster.indexBuffer = item.Geometry().indexBuffer;
    caster.indexCount = item.Geometry().indexCount;
    caster.item = &item;
    caster.skinned = skinned;
    // 影キャッシュ (静的な影を再利用する仕組み) の対象になるメッシュでも、このフレームに動いたものは、キャッシュではなく毎回描く影にだけ出す。
    // そのため、ワールド行列が前フレームと同じ (動いていない) ことを canCache の条件にしている。
    const bool cachePunctual = info.punctualMask != 0 && view.state.staticPunctualShadowCache.atlas.IsValid();
    const bool canCache = (cacheDirectional || cachePunctual)
        && IsDirectionalShadowBakeMesh(object, item)
        && std::memcmp(&object.world, &object.previousWorld, sizeof(object.world)) == 0;
    // 頂点とインデックスの内容のバージョンが 0 でない (内容が確定している) ときだけ、方向光の静的キャッシュの対象にできる。
    caster.staticCache = cacheDirectional && canCache && item.Geometry().vertexContentVersion != 0 && item.Geometry().indexContentVersion != 0;
    caster.punctualCache = cachePunctual && canCache;
    caster.world = object.world;
    if (info.hasBounds) {
        caster.worldSphere = {info.bounds.center.x, info.bounds.center.y, info.bounds.center.z, info.bounds.radius};
    }
    caster.lodDither = object.lodDither;
    caster.skinClusterDisplacement = object.skinClusterDisplacement;
    // 頂点シェーダーでスキニングする項目か。準備済みのスキニング結果も変形済みの頂点バッファーも無いときだけ、頂点シェーダー側で骨の変形を行う。
    const bool vertexSkinning = skinned && !item.Geometry().preparedSkinning && !item.Geometry().deformedVertexBuffer.IsValid();
    // 使う頂点バッファーを決める。スキンメッシュなら、頂点シェーダーで変形する元の頂点か、変形済みの頂点を使う。
    caster.vertexBuffer = item.Geometry().vertexBuffer;
    if (skinned) {
        caster.vertexBuffer = vertexSkinning ? item.Geometry().skinningVertexBuffer
            : item.Geometry().deformedVertexBuffer;
    }
    // 頂点シェーダースキニングなら専用の影シェーダー、それ以外は通常の影シェーダー。
    const auto& shadow = view.draw.visibility.core.Owner<ShadowResources>();
    caster.shader = vertexSkinning ? shadow.skinnedShadowShader : shadow.shadowShader;
    if (vertexSkinning) {
        caster.skinningCB = object.skinningPalette;
        caster.gpuBones = object.gpuBones;
    }
    return caster;
}

} // namespace

void ShadowCasterCollector::Collect(std::vector<ShadowCaster>& outCasters, bool skinned, uint32_t bakedCascadeBit) const
{
    // 影を落とす物体 (caster) を、影の描画パスの前に集める本体。物体ごとに、どのカスケード・どの点光源の影に映るかをビットマスクで調べ、
    // 映るものだけを outCasters へ追加する。skinned で静的/スキンの別を指定する。
    // 保存しておいた値を、短い名前で取り出す。
    const ShadowViewParts& view = m_view;
    const ViewCore& core = view.draw.visibility.core;
    const RenderLightingInput& lighting = core.PassInputs().Lighting();
    const uint32_t updateMask = m_updateMask;
    const math::Matrix4& sortView = m_sortView;
    const spatial_detail::CandidateBatch* candidates = m_candidates;
    // 候補が指定されていればその一覧、無ければシーン全体を調べる。
    const auto& input = candidates ? *candidates->snapshot : SceneInput(core.PassInputs());
    // スキンメッシュ用の影シェーダーが無ければ描けないので、何も集めない。
    if (skinned && !core.Owner<ShadowResources>().skinnedShadowShader.IsValid()) {
        return;
    }
    // 物体 1 つを調べて、影を落とすメッシュ項目を outCasters へ足す関数 (ラムダ)。
    // カメラと距離判定の条件は、このビューの全候補で共通。
    const auto distanceQuery = MakeVisibilityQuery(view.draw.visibility);
    const auto collectObject = [&](const RenderObject& object) {
        // 指定した種類 (静的/スキン) と違う物体、このビューに映らない物体、影を落とさない設定の物体、色を描けない物体は対象外。
        if (object.skinned != skinned || !MatchesView(core.CullingMask(), object) || !object.castShadows || !object.colorEligible) {
            return;
        }
        // 物体を囲む境界球。半径が 0 以下なら境界が分からないとして扱う (hasBounds が false)。
        const auto bounds = RenderBounds(view.draw.visibility.culling, object);
        const bool hasBounds = bounds.radius > 0.0f;
        // 描画距離の外にある物体は、影も落とさない。
        if (hasBounds && !renderer::IsWithinDrawDistance(distanceQuery,
            { bounds.center, bounds.radius, DrawDistance(view.draw.visibility.culling, object) })) {
            return;
        }
        // どのカスケード (方向光) と、どの点光源・スポットライトの影の範囲に入るかを、ビットマスクで求める。
        // どちらも 0 なら、どの影にも映らないので物体ごと対象外。
        const uint32_t cascadeMask = shadow_visibility_detail::ComputeCascadeMask(lighting, updateMask, bounds, hasBounds);
        const uint32_t punctualMask = shadow_visibility_detail::ComputePunctualMask(lighting, bounds, hasBounds);
        if (cascadeMask == 0 && punctualMask == 0) {
            return;
        }
        const math::Vector3 worldPosition{ object.world.m[0][3], object.world.m[1][3], object.world.m[2][3] };
        // 光源から見た奥行きのキー。描画順 (手前から奥) の並べ替えに使う。境界があれば境界球の中心、無ければ物体の位置で計算する。
        const float depthKey = ComputeLightDepthKey(sortView, hasBounds ? bounds.center : worldPosition);
        // 物体が持つメッシュ項目を 1 つずつ見る。影を落とすのは、色ジオメトリを持つ不透明なものだけ。
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || !IsOpaqueBlend(item.material.capabilities.blend)) {
                continue;
            }
            // 焼き済み (ベイク済み) の静的な影が使えるカスケードなら、そのカスケードはこの項目のマスクから外し、毎フレーム描く対象にしない。
            const uint32_t itemCascadeMask = (cascadeMask & bakedCascadeBit) && IsDirectionalShadowBakeMesh(object, item)
                ? cascadeMask & ~bakedCascadeBit : cascadeMask;
            if (itemCascadeMask == 0 && punctualMask == 0) {
                continue;
            }
            // 影の描画 1 件ぶんの情報を集める。
            outCasters.push_back(MakeShadowCaster(view, object, item, skinned,
                { itemCascadeMask, punctualMask, depthKey, bounds, hasBounds }, m_staticCascadeMask != 0));
        }
    };
    // 候補が指定されていれば候補だけ、無ければシーン内のすべての物体を調べる。
    if (candidates) {
        for (size_t position = 0; position < candidates->Size(); ++position) {
            collectObject(input.Objects()[candidates->ObjectIndex(position)]);
        }
    } else {
        for (const auto& object : input.Objects()) {
            collectObject(object);
        }
    }
}

void PrepareDirectionalShadowBatchOrder(std::vector<ShadowCaster>& casters,
    std::vector<DirectionalShadowBatchEntry>& batchOrder)
{
    // 方向光の影を描くときに、同じメッシュをまとめて描く (バッチ) ための並び順を作る関数。まとめられる caster を選び、バッチ用のキー順に並べた表を batchOrder へ作る。
    FBZZ_PROFILE_SCOPE("ShadowVisibility::OrderDirectionalMeshes");
    batchOrder.reserve(casters.size());
    for (size_t casterIndex = 0; casterIndex < casters.size(); ++casterIndex) {
        auto& caster = casters[casterIndex];
        // まとめられない caster は飛ばす。カスケードに映らない・項目が無い・スキン・静的キャッシュ対象・LOD ディザ中・深度キーが不正 (非有限) のもの。
        if (caster.cascadeMask == 0 || !caster.item || caster.skinned || caster.staticCache || caster.lodDither != 0.0f
            || !std::isfinite(caster.depthKey)) {
            continue;
        }
        const auto& material = caster.item->material;
        // アルファで切り抜く材質は、材質ごとに専用の処理が要るので、まとめない。
        if (material.alphaCutoff > 0.0f) {
            continue;
        }
        // 風で揺れる材質も、同様にまとめない。
        if (ReadShadowWindStrength(material) > 0.0f) {
            continue;
        }

        caster.directionalBatchable = true;
        batchOrder.push_back({DirectionalShadowBatchKey(caster), casterIndex});
    }

    // キーが同じメッシュは、元の光源深度順を保つ。
    std::sort(batchOrder.begin(), batchOrder.end(), [](const auto& left, const auto& right) {
        return std::tie(left.key, left.casterIndex) < std::tie(right.key, right.casterIndex);
    });
}

} // namespace fbzz::renderer::shadow_detail
