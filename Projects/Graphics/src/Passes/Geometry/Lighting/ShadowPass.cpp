/// @file    ShadowPass.cpp
/// @brief   カスケードシャドウマップ描画 (静的メッシュ + スキンドメッシュ + Terrain)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
/// @note 1 枚の深度テクスチャを 2x2 のタイルへ分け、カスケードごとに別タイルへ描き込む
/// @note (アトラス)。カスケードの分割位置・行列・タイル矩形は RenderSystem が
/// @note RenderPassContext::shadowCascades へ組み立て済みで、このパスは
/// @note 「タイルを選ぶ → frameCB をそのカスケードの行列へ差し替える → caster を提出」
/// @note を分割数ぶん繰り返すだけになっている。
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Effects/Animation/ComputedSkinningOutput.hpp>
#include "../Instancing/InstanceShadowBatch.hpp"
#include "ShadowCasterVisibility.hpp"
#include "../Surfaces/TerrainShadowBatch.hpp"
#include "../../../Renderer/Visibility/GpuCullDrawQueue.hpp"
#include "../../../Renderer/Visibility/RenderSceneSpatialQueries.hpp"
#include <Graphics/Passes/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Passes/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Passes/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Pipeline/Geometry/InstanceBatch.hpp>
#include "Graphics/Renderer/Commands/DrawCall.hpp"
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Passes/Geometry/Lighting/ShadowPass.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace fbzz::renderer {

namespace {

constexpr int NEAR_VEGETATION_SHADOW_CASCADES = 2;
constexpr size_t WIND_STRENGTH_OFFSET = 68;

float ReadShadowWindStrength(const RenderMaterial& material)
{
    float strength = 0.0f;
    std::memcpy(&strength, material.gbufferParams.data() + WIND_STRENGTH_OFFSET, sizeof(strength));
    return strength;
}

/// @brief 切り抜き・風のある材質の影が ResourceManager ごとに 1 つ持つ GPU 資源。
/// @note 寿命は ResourceManager::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note 影の提出と PSO の要求は作られた資源を使うだけで、リセット世代は見ない。
struct MaskedShadowResources final : IGpuResourceOwner {
    std::array<ResourceHandle<ShaderTag>,3> shaders{}; ///< 静的・束ね描き・スキンドの順の切り抜き影シェーダー。
    ResourceHandle<ConstantBufferTag> material; ///< 切り抜き材質の定数。
    std::array<uint8_t,96> lastMaterial{}; ///< 直前に material へ書いた内容。同じなら書き直さない。
    bool hasMaterial=false; ///< lastMaterial が有効か。

    void CreateResources(ResourceManager& resources) override
    {
        constexpr std::array<const char*,3> paths{"Assets/Shaders/Pipeline/Shadow/AlphaShadow.hlsl",
            "Assets/Shaders/Pipeline/Shadow/AlphaShadowInstanced.hlsl","Assets/Shaders/Pipeline/Shadow/AlphaShadowSkinned.hlsl"};
        for (size_t i=0; i<3; ++i) {
            shaders[i]=resources.Shaders().Load(paths[i]);
        }
        material=resources.Buffers().CreateConstant(96);
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        resources.Release(material);
        // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
        shaders={};
        material={};
        lastMaterial={};
        hasMaterial=false;
    }
};
MaskedShadowResources& MaskedShadows(ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<MaskedShadowResources>();
}

/// @brief ShadowCaster — 深度専用パスへ流す 1 描画分の最小情報。
/// @note 光源に近い順に並べてから描く。シャドウマップは深度専用なので、手前を先に描けば
/// @note GPU の Hi-Z が後続の遮蔽フラグメントを捨てられる。逆順だと同じ画素を描き直す量が
/// @note 増え、床・壁が重なるシーンではそのまま実行時間に効く。
struct ShadowCaster {
    float    depthKey  = 0.0f;   ///< ライト方向に沿った距離 (小さいほど光源に近い)
    uint32_t objectId  = 0;      ///< 同一オブジェクト由来の submesh を判別する
    /// @note このメッシュを描くカスケードのビットマスク (bit i = カスケード i)。収集・bounds 計算・
    /// @note ソートはカスケード間で共有し、描画時はこのマスクを見て投げるだけにする。
    uint32_t cascadeMask = 0;
    /// @note このメッシュを描く Spot / Point シャドウスロットのビットマスク。cascadeMask とは判定
    /// @note 基準が違う (カスケードは正射影でワールド半径から一意、Spot/Point は透視投影で深度依存)。
    uint32_t punctualMask = 0;
    renderer::ResourceHandle<renderer::BufferTag>         vertexBuffer;
    renderer::ResourceHandle<renderer::BufferTag>         indexBuffer;
    uint32_t                                              indexCount = 0;
    const renderer::RenderMeshItem*                       item = nullptr;
    bool                                                  skinned = false;
    bool                                                  staticCache = false;
    bool                                                  punctualCache = false; ///< 固定 Spot の静的深度へ入れられる形状か。
    bool                                                  directionalBatchable = false; ///< 動的な方向光の描画順を差し替えられる形状か。
    renderer::ResourceHandle<renderer::ShaderTag>         shader;
    renderer::ResourceHandle<renderer::ConstantBufferTag> skinningCB; ///< 無効 = 静的メッシュ
    math::Matrix4                                         world;
    math::Vector4                                         worldSphere{0, 0, 0, -1};
    /// @note LOD クロスフェード中のディザしきい値。影も本体と同じ市松で抜かないと、
    /// @note 遷移中だけ 2 レベルぶんの影が重なって濃くなる。
    float                                                 lodDither = 0.0f;
    float                                                 skinClusterDisplacement = -1.0f;
    RenderGpuBonePalette gpuBones;
};

/// @brief ライト空間の深度キー。ライトビューの第 3 行 (ライト前方への射影) で中心を射影し、
/// @note 視線方向の距離を取り出す。
/// @note 全カスケードは同じ lightDir/up で LookAt するため view 第 3 行の xyz は同一で、
/// @note 違いは eye 由来の平行移動項 m[2][3] だけ。この項は全 caster に同じ定数として乗る
/// @note ため、光源に近い順の並びはカスケードに依存せず、ソートは 1 回で済む。
float ComputeLightDepthKey(const math::Matrix4& lightView, const math::Vector3& center)
{
    return lightView.m[2][0] * center.x
         + lightView.m[2][1] * center.y
         + lightView.m[2][2] * center.z
         + lightView.m[2][3];
}

void CollectMeshShadowCasters(RenderPassContext& ctx, uint32_t updateMask,
    const math::Matrix4& sortView, std::vector<ShadowCaster>& outCasters, bool skinned,
    const spatial_detail::CandidateBatch* candidates, uint32_t bakedCascadeBit)
{
    const auto& input = candidates ? *candidates->snapshot : SceneInput(ctx);
    const auto& h = ctx.handles;
    if (skinned && !h.shadowSkinnedShader.IsValid()) {
        return;
    }
    const auto collectObject = [&](const RenderObject& object) {
        if (object.skinned != skinned || !MatchesView(ctx, object) || !object.castShadows || !object.colorEligible) {
            return;
        }
        const auto bounds = RenderBounds(ctx, object);
        const bool hasBounds = bounds.radius > 0.0f;
        if (hasBounds && !renderer::IsWithinDrawDistance(CullingView(ctx),
            { bounds.center, bounds.radius, DrawDistance(ctx, object) })) {
            return;
        }
        const uint32_t cascadeMask = shadow_visibility_detail::ComputeCascadeMask(ctx, updateMask, bounds, hasBounds);
        const uint32_t punctualMask = shadow_visibility_detail::ComputePunctualMask(ctx, bounds, hasBounds);
        if (cascadeMask == 0 && punctualMask == 0) {
            return;
        }
        const math::Vector3 worldPosition{ object.world.m[0][3], object.world.m[1][3], object.world.m[2][3] };
        const float depthKey = ComputeLightDepthKey(sortView, hasBounds ? bounds.center : worldPosition);
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || item.material.capabilities.blend != renderer::BlendMode::OPAQUE_BLEND) {
                continue;
            }
            const uint32_t itemCascadeMask = (cascadeMask & bakedCascadeBit) && IsDirectionalShadowBakeMesh(object, item)
                ? cascadeMask & ~bakedCascadeBit : cascadeMask;
            if (itemCascadeMask == 0 && punctualMask == 0) {
                continue;
            }
            ShadowCaster caster;
            // Skinned item bounds describe the bind pose; only the object's current-pose bounds can reject its shadow.
            /// @see Docs/design/gpu-skinning-demand.md directional / punctual shadow の現在姿勢契約。
            caster.cascadeMask = itemCascadeMask;
            caster.punctualMask = punctualMask;
            caster.depthKey = depthKey;
            caster.objectId = item.Geometry().objectIndex + 1;
            caster.indexBuffer = item.Geometry().indexBuffer;
            caster.indexCount = item.Geometry().indexCount;
            caster.item = &item;
            caster.skinned = skinned;
            // A marked mesh that moves this frame must appear only in the live depth.
            const bool cacheDirectional = ctx.staticShadowCache.cascadeMask != 0;
            const bool cachePunctual = punctualMask != 0 && ctx.staticPunctualShadowCache.atlas.IsValid();
            const bool canCache = (cacheDirectional || cachePunctual)
                && IsDirectionalShadowBakeMesh(object, item)
                && std::memcmp(&object.world, &object.previousWorld, sizeof(object.world)) == 0;
            caster.staticCache = cacheDirectional && canCache && item.Geometry().vertexContentVersion != 0 && item.Geometry().indexContentVersion != 0;
            caster.punctualCache = cachePunctual && canCache;
            caster.world = object.world;
            if (hasBounds) {
                caster.worldSphere = {bounds.center.x, bounds.center.y, bounds.center.z, bounds.radius};
            }
            caster.lodDither = object.lodDither;
            caster.skinClusterDisplacement = object.skinClusterDisplacement;
            const bool vertexSkinning = skinned && !item.Geometry().preparedSkinning && !item.Geometry().deformedVertexBuffer.IsValid();
            caster.vertexBuffer = skinned ? (vertexSkinning ? item.Geometry().skinningVertexBuffer
                : item.Geometry().deformedVertexBuffer) : item.Geometry().vertexBuffer;
            caster.shader = vertexSkinning ? h.shadowSkinnedShader : h.shadowShader;
            if (vertexSkinning) { caster.skinningCB = object.skinningPalette; caster.gpuBones = object.gpuBones; }
            outCasters.push_back(caster);
        }
    };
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

void CollectStaticMeshShadowCasters(RenderPassContext& ctx, uint32_t updateMask,
    const math::Matrix4& sortView, std::vector<ShadowCaster>& outCasters,
    const spatial_detail::CandidateBatch* candidates, uint32_t bakedCascadeBit)
{
    CollectMeshShadowCasters(ctx, updateMask, sortView, outCasters, false, candidates, bakedCascadeBit);
}

void CollectSkinnedMeshShadowCasters(RenderPassContext& ctx, uint32_t updateMask,
    const math::Matrix4& sortView, std::vector<ShadowCaster>& outCasters,
    const spatial_detail::CandidateBatch* candidates = nullptr)
{
    CollectMeshShadowCasters(ctx, updateMask, sortView, outCasters, true, candidates, 0);
}

enum class ShadowCasterFilter { ALL, STATIC_ONLY, DYNAMIC_ONLY };

/// @brief 光源からの深度帯と、インスタンス描画を共有できるメッシュ・描画状態のキーを作る。
auto DirectionalShadowBatchKey(const ShadowCaster& caster)
{
    constexpr float DEPTH_BAND_METERS = 12.0f;
    const auto& vertices = caster.vertexBuffer;
    const auto& indices = caster.indexBuffer;
    const auto& material = caster.item->material;
    return std::tuple{std::floor(caster.depthKey / DEPTH_BAND_METERS),
        vertices.owner, vertices.id, vertices.gen, indices.owner, indices.id, indices.gen,
        caster.indexCount, material.doubleSided, material.depthBias,
        std::bit_cast<uint32_t>(material.depthBiasSlope)};
}

struct DirectionalShadowBatchEntry {
    decltype(DirectionalShadowBatchKey(std::declval<const ShadowCaster&>())) key; ///< 深度帯とメッシュの比較キー。
    size_t casterIndex; ///< 元の深度順配列の位置。同値のときの順序も表す。
};

/// @brief 方向光の全カスケードで共有する、動的メッシュのインスタンス描画順を作る。
/// @param[in,out] casters 光源に近い順に並んだキャスター。差し替え可能な位置を記録する。
/// @param[out] batchOrder 元のキャスター位置と比較キー。呼び出し元のバッファを再利用する。
/// @note カスケードのビットで後から絞っても比較キーと同値時の順序は同じ。
void PrepareDirectionalShadowBatchOrder(std::vector<ShadowCaster>& casters,
    std::vector<DirectionalShadowBatchEntry>& batchOrder)
{
    FBZZ_PROFILE_SCOPE("ShadowVisibility::OrderDirectionalMeshes");
    batchOrder.reserve(casters.size());
    for (size_t casterIndex = 0; casterIndex < casters.size(); ++casterIndex) {
        auto& caster = casters[casterIndex];
        if (caster.cascadeMask == 0 || !caster.item || caster.skinned || caster.staticCache || caster.lodDither != 0.0f
            || !std::isfinite(caster.depthKey)) {
            continue;
        }
        const auto& material = caster.item->material;
        if (material.alphaCutoff > 0.0f) {
            continue;
        }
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

/// @brief EmitShadowCasters — 収集済み caster のうち、指定ビューに属するものを描画する。
/// @param[in] punctual false なら cascadeMask の bit viewIndex を、true なら punctualMask を見る。
/// @param[in] directionalBatchOrder 動的な方向光を描くときに共有するソート済みキャスター。空なら差し替えない。
/// @pre 配列は呼び出し前にソート済みであること (`ComputeLightDepthKey` 参照。ソートは 1 回でよい)。
/// @note b1 は 1 本を使い回すため更新と Submit は交互に行う。同一オブジェクトの連続 submesh は
/// @note world が同じなので InstanceBatcher が載せ直しを省く。
/// @note 方向光の動的な不透明メッシュ以外は、収集時の深度順を使う。
void EmitShadowCasters(RenderPassContext& ctx,
                       const std::vector<ShadowCaster>& casters,
                       int viewIndex, bool punctual,
                       const math::Matrix4& viewProjection, uint32_t viewportSize,
                       ShadowCasterFilter filter = ShadowCasterFilter::ALL,
                       std::span<const DirectionalShadowBatchEntry> directionalBatchOrder = {})
{
    auto& h = ctx.handles;

    const uint32_t viewBit = 1u << viewIndex;
    const MeshletClusterView clusterView{viewProjection, viewportSize, viewportSize};

    // 変種を渡すのは静的メッシュ用のシェーダーで描く caster だけ。VS スキニングへ落ちた
    // caster は shader が違うので prototype が一致せず、束ねられずに 1 件ずつ出る。
    const auto gpuFrustum = math::Frustum::FromViewProjection(viewProjection);
    auto& masked=MaskedShadows(ctx.resources);
    InstanceBatcher maskedBatch(ctx,masked.shaders[0],ctx.settings.gpuInstancing ? masked.shaders[1] : ResourceHandle<ShaderTag>{},true,&gpuFrustum);
    InstanceBatcher batcher(ctx, h.shadowShader,
                            ctx.settings.gpuInstancing
                                ? h.shadowInstancedShader
                                : renderer::ResourceHandle<renderer::ShaderTag>{},
                            true, &gpuFrustum);

    auto nextBatch = directionalBatchOrder.begin();
    for (const auto& casterSlot : casters) {
        const uint32_t mask = punctual ? casterSlot.punctualMask : casterSlot.cascadeMask;
        if ((mask & viewBit) == 0) {
            continue;
        }
        const bool cacheable = punctual ? casterSlot.punctualCache : casterSlot.staticCache;
        if (filter != ShadowCasterFilter::ALL && (filter == ShadowCasterFilter::STATIC_ONLY) != cacheable) {
            continue;
        }

        // アルファや風などを持つ形状の位置は維持し、差し替え可能な位置だけをこのタイルの順序で埋める。
        const auto* orderedCaster = &casterSlot;
        if (!directionalBatchOrder.empty() && casterSlot.directionalBatchable) {
            const auto next = std::find_if(nextBatch, directionalBatchOrder.end(), [&](const auto& entry) {
                return (casters[entry.casterIndex].cascadeMask & viewBit) != 0;
            });
            assert(next != directionalBatchOrder.end());
            orderedCaster = &casters[next->casterIndex];
            nextBatch = next + 1;
        }
        const auto& caster = *orderedCaster;

        PerObjectCB objData{};
        objData.world          = caster.world;
        objData.objectParams.x = caster.lodDither;
        objData.objectParams.z = caster.gpuBones.current.IsValid() ? 1.0f : 0.0f;
        objData.objectParams.w = static_cast<float>(caster.gpuBones.currentOffset);

        renderer::DrawCall dc;
        dc.vertexBuffer       = caster.vertexBuffer;
        dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = caster.gpuBones.current;
        if (caster.skinned && caster.item && !BindPreparedSkinningOutput(*caster.item, dc)) {
            continue;
        }
        if (caster.skinned && caster.item && caster.item->Geometry().deformedVertexBuffer.IsValid()
            && !caster.skinningCB.IsValid()) {
            dc.deformationSource = caster.item->Geometry().skinningVertexBuffer;
        }
        dc.indexBuffer        = caster.indexBuffer;
        dc.indexCount         = caster.indexCount;
        dc.shader             = caster.shader;
        dc.pipelineState      = h.defaultPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        const bool alpha = caster.item && caster.item->material.alphaCutoff > 0.0f;
        const float windStrength = caster.item ? ReadShadowWindStrength(caster.item->material) : 0.0f;
        const bool maskedSurface = alpha || windStrength > 0.0f;
        if (windStrength > 0.0f) {
            dc.constantBuffers[cb::POSTPROC] = MeshletWindFrame(ctx);
        }
        if (caster.item) {
            const auto& material = caster.item->material;
            // 通常の影 PS は LOD 遷移時の画素破棄だけを行う。
            const bool depthOnly = !maskedSurface && !caster.skinned && caster.lodDither == 0.0f
                && ctx.settings.geometryDrawMode == GeometryDrawMode::CPU;
            if (depthOnly) {
                dc.pipelineState = GetOrCreateOpaqueShadowPSO(ctx.resources, material.doubleSided,
                    material.depthBias, material.depthBiasSlope);
            } else {
                dc.pipelineState = GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND,
                    material.doubleSided, material.depthBias, material.depthBiasSlope, false);
            }
        }
        if (maskedSurface) {
            batcher.Flush();
            const auto& material=caster.item->material;
            dc.shader=caster.skinningCB.IsValid() ? masked.shaders[2] : masked.shaders[0];
            if (!ctx.resources.Get(dc.shader) || !ctx.resources.Get(masked.material)) {
                continue;
            }
            if (!masked.hasMaterial || masked.lastMaterial!=material.gbufferParams) {
                maskedBatch.Flush();
                ctx.resources.Update(masked.material,material.gbufferParams.data(),material.gbufferParams.size());
                masked.lastMaterial=material.gbufferParams; masked.hasMaterial=true;
            }
            dc.constantBuffers[cb::MATERIAL]=masked.material;
            for (size_t i=0; i<material.textures.size(); ++i) {
                dc.textures[i]=material.textures[i];
            }
        } else {
            maskedBatch.Flush();
        }
        if (caster.skinningCB.IsValid() && !caster.gpuBones.current.IsValid()) {
            dc.constantBuffers[cb::SKINNING] = caster.skinningCB;
        }
        // VS スキニングの caster は b1 の world も使うが、束ねないので従来どおり載る。
        if (ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && caster.item) {
            renderer::DrawCall meshCall = dc;
            auto objectClusterView = clusterView;
            if (caster.skinned) {
                objectClusterView.skinDisplacement = caster.skinClusterDisplacement;
            }
            const auto meshPass = maskedSurface ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
            if (TryPrepareMeshletDraw(ctx.resources, ctx.renderer, viewProjection, caster.world,
                meshPass, *caster.item, caster.skinned, meshCall, true, false,
                !caster.staticCache && caster.lodDither == 0.0f ? &objectClusterView : nullptr)) {
                batcher.Flush();
                maskedBatch.Flush();
                ctx.resources.Update(h.objectCB, &objData, sizeof(objData));
                meshCall.constantBuffers[cb::OBJECT] = h.objectCB;
                SubmitMeshletDraw(ctx, meshCall, meshPass);
                batcher.InvalidateObjectConstants();
                maskedBatch.InvalidateObjectConstants();
                continue;
            }
        }
        if (maskedSurface) {
            maskedBatch.Add(dc,objData,caster.worldSphere);
        }
        else {
            batcher.Add(dc, objData, caster.worldSphere);
        }
    }
    batcher.Flush();
    maskedBatch.Flush();
}

struct ShadowSelections {
    const PreparedInstanceShadowBatch& instances;
    const PreparedTerrainShadowBatch& terrain;
    std::span<const uint8_t> receipts;
    std::span<const DirectionalShadowBatchEntry> directionalBatchOrder; ///< 方向光のカスケード間で共有するインスタンス描画順。
};

enum class ShadowTilePhase { ALL, OCCLUDERS, INSTANCES };

void PrepareShadowAtlasHiZ(RenderPassContext& ctx, ResourceHandle<RenderTargetTag> atlas,
    std::span<InstanceShadowView> views, uint32_t viewMask)
{
    uint32_t left = UINT32_MAX, top = UINT32_MAX, right = 0, bottom = 0;
    for (size_t index = 0; index < views.size(); ++index) {
        if ((viewMask & (1u << index)) == 0) {
            continue;
        }
        const auto& view = views[index];
        left = (std::min)(left, view.viewportX);
        top = (std::min)(top, view.viewportY);
        right = (std::max)(right, view.viewportX + view.viewportSize);
        bottom = (std::max)(bottom, view.viewportY + view.viewportSize);
    }
    if (left >= right || top >= bottom) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ShadowVisibility::BuildHiZ");
    const auto hierarchy = BuildGpuHiZ(ctx.renderer, ctx.resources, atlas, left, top, right - left, bottom - top);
    if (!hierarchy.depths.IsValid()) {
        return;
    }
    for (size_t index = 0; index < views.size(); ++index) {
        if ((viewMask & (1u << index)) == 0) {
            continue;
        }
        auto& view = views[index];
        view.hierarchy = hierarchy;
        view.viewportX -= left;
        view.viewportY -= top;
    }
}

struct BakedDepthRestoreConstants {
    math::Matrix4 cascadeToBakeClip;
    math::Vector4 sampling;
};
static_assert(sizeof(BakedDepthRestoreConstants) == 80 && sizeof(BakedDepthRestoreConstants) <= sizeof(PerObjectCB));

void RestoreCachedShadowDepth(RenderPassContext& ctx, ResourceHandle<TextureTag> depth)
{
    DrawCall restore;
    restore.vertexCount = 3;
    restore.shader = ctx.handles.depthCopyShader;
    restore.pipelineState = ctx.handles.defaultPSO;
    restore.textures[srv::DEPTH] = depth;
    SubmitCountedShadow(ctx, restore);
}

/// @note RenderShadowCascade — カスケード 1 枚をアトラスの担当タイルへ描く。
/// @note casters は全カスケード共通のソート済み配列。ここでは cascadeMask で絞って投げるだけ。
void RenderShadowCascade(RenderPassContext& ctx, const ShadowCascade& cascade,
                         int cascadeIndex, size_t selectionIndex, const std::vector<ShadowCaster>& casters,
                         const ShadowSelections& selections,
                         bool usesBakedStaticDepth, ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase)
{
    // このカスケードのタイルへビューポートを絞る。SetRenderTarget はビューポートを
    // RT 全体へ戻すため、必ずその後に呼ぶ。
    ctx.renderer.SetViewport(cascade.viewportX, cascade.viewportY,
                             cascade.viewportSize, cascade.viewportSize);

    if (usesBakedStaticDepth && phase != ShadowTilePhase::INSTANCES) {
        FBZZ_PROFILE_SCOPE("DirectionalShadowBake::Restore");
        const auto& baked = ctx.directionalShadowBake;
        const BakedDepthRestoreConstants constants{baked.cascadeToBakeClip,
            {baked.cascadeToBakeClip.m[2][2], baked.maxSmoothDepthStep, baked.sourceDepthBias, 0.0f}};
        ctx.resources.Update(ctx.handles.objectCB, &constants, sizeof(constants));
        DrawCall restore;
        restore.vertexCount = 3;
        restore.shader = baked.restoreShader;
        restore.pipelineState = baked.restorePipeline;
        restore.textures[srv::BAKED_DEPTH_PACKED] = baked.depth;
        restore.constantBuffers[cb::OBJECT] = ctx.handles.objectCB;
        SubmitCountedShadow(ctx, restore);
    }
    if (staticDepth.IsValid() && phase != ShadowTilePhase::INSTANCES) {
        // 同じアトラス座標の深度を復元し、後続の動的キャスターと同じ深度テストに通す。
        RestoreCachedShadowDepth(ctx, staticDepth);
    }

    // Auto Bake の代替描画と中・遠景のタイルでは葉を静止形状で描く。
    /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine#disabling-mesh-deformation-at-a-distance Disabling Mesh Deformation at a Distance.
    PerFrameCB lightFrameData{};
    lightFrameData.viewProjection = cascade.viewProjection;
    lightFrameData.view = cascade.view;
    lightFrameData.cameraPos = cascade.eyePos;
    lightFrameData.isOrthographic = 1.0f;
    const bool farCascade = cascadeIndex >= NEAR_VEGETATION_SHADOW_CASCADES
        && cascade.texelWorldSize > 0.0f && std::isfinite(cascade.texelWorldSize);
    lightFrameData.cameraPassFlag = (ctx.directionalShadowBakeEnabled || farCascade) ? 1.0f : 0.0f;
    ctx.resources.Update(ctx.handles.frameCB, &lightFrameData, sizeof(PerFrameCB));

    if (phase != ShadowTilePhase::INSTANCES) {
        EmitShadowCasters(ctx, casters, cascadeIndex, false, cascade.viewProjection, cascade.viewportSize,
            staticDepth.IsValid() ? ShadowCasterFilter::DYNAMIC_ONLY : ShadowCasterFilter::ALL,
            selections.directionalBatchOrder);
        SubmitTerrainShadowBatchView(ctx, cascade.frustum, cascade.viewProjection, ctx.handles.shadowShader, ctx.handles.defaultPSO,
            ctx.handles.frameCB, ctx.handles.objectCB, selections.terrain, selectionIndex, selections.receipts, usesBakedStaticDepth,
            staticDepth.IsValid() ? TerrainShadowCasterFilter::DYNAMIC_ONLY : TerrainShadowCasterFilter::ALL);
    }
    if (phase != ShadowTilePhase::OCCLUDERS) {
        SubmitInstanceShadowBatchView(ctx, selections.instances, selectionIndex, selections.receipts, ctx.handles.frameCB);
        SubmitFiberShadowCasters(ctx, lightFrameData, cascade.frustum);
    }
}

/// @note RenderPunctualShadowView — Spot / Point のタイル 1 枚を描く。
/// @note カスケードとの違いはビューポートと行列の出どころだけで、提出の流れは同一。
void RenderPunctualShadowView(RenderPassContext& ctx, const PunctualShadowView& view,
                              int viewIndex, size_t selectionIndex, const std::vector<ShadowCaster>& casters,
                              const ShadowSelections& selections, ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase)
{
    ctx.renderer.SetViewport(view.viewportX, view.viewportY,
                             view.viewportSize, view.viewportSize);

    PerFrameCB lightFrameData{};
    lightFrameData.viewProjection = view.viewProjection;
    lightFrameData.view = view.view;
    lightFrameData.cameraPos = view.eyePos;
    ctx.resources.Update(ctx.handles.frameCB, &lightFrameData, sizeof(PerFrameCB));

    if (phase != ShadowTilePhase::INSTANCES) {
        if (staticDepth.IsValid()) {
            RestoreCachedShadowDepth(ctx, staticDepth);
        }
        EmitShadowCasters(ctx, casters, viewIndex, true, view.viewProjection, view.viewportSize,
            staticDepth.IsValid() ? ShadowCasterFilter::DYNAMIC_ONLY : ShadowCasterFilter::ALL);
        SubmitTerrainShadowBatchView(ctx, view.frustum, view.viewProjection, ctx.handles.shadowShader, ctx.handles.defaultPSO,
            ctx.handles.frameCB, ctx.handles.objectCB, selections.terrain, selectionIndex, selections.receipts, false);
    }
    if (phase != ShadowTilePhase::OCCLUDERS) {
        SubmitInstanceShadowBatchView(ctx, selections.instances, selectionIndex, selections.receipts, ctx.handles.frameCB);
        SubmitFiberShadowCasters(ctx, lightFrameData, view.frustum);
    }
}

/// @brief 同じライト投影・同じ静的形状が入っているタイルだけを再利用する。
ResourceHandle<TextureTag> PrepareStaticPunctualDepth(RenderPassContext& ctx,
    std::span<const PunctualShadowView> views, std::vector<ShadowCaster>& casters)
{
    auto& cache = ctx.staticPunctualShadowCache;
    if (!cache.atlas.IsValid() || views.empty()) {
        return {};
    }
    const auto atlas = ctx.Res().Target(resname::STATIC_PUNCTUAL_SHADOW_MAP);
    auto& resources = ctx.resources;
    const bool dedicatedAtlas = atlas == cache.atlas && atlas != ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP);
    const auto depth = dedicatedAtlas ? resources.RenderTargets().GetDepthTexture(atlas) : ResourceHandle<TextureTag>{};
    if (!resources.Get(depth) || !resources.Get(ctx.handles.depthCopyShader) || !resources.Get(ctx.handles.defaultPSO)
        || !resources.Get(ctx.handles.shadowShader) || !resources.Get(ctx.handles.frameCB)
        || !resources.Get(ctx.handles.objectCB) || !ctx.renderer.GetCapabilities().depthRegionClear) {
        return {};
    }

    // 範囲に入った静的キャスターの署名をタイルへ集約する。列挙順の変化では深度を作り直さない。
    constexpr uint64_t HASH_OFFSET = 14695981039346656037ull;
    constexpr uint64_t HASH_PRIME = 1099511628211ull;
    const auto append = [](uint64_t& key, uint64_t value) { key = (key ^ value) * HASH_PRIME; };
    const auto appendMatrix = [&append](uint64_t& key, const math::Matrix4& matrix) {
        for (const auto& row : matrix.m) {
            for (float value : row) {
                append(key, std::bit_cast<uint32_t>(value));
            }
        }
    };
    uint32_t enabledMask = 0;
    for (size_t index = 0; index < views.size(); ++index) {
        if (views[index].cacheStaticDepth && views[index].viewportSize != 0) {
            enabledMask |= 1u << index;
        }
    }
    // ラスタ抽出はバッファ内容版を読まない。静的候補だけをまとめて照会し、RHI との同期を一度にする。
    std::vector<ShadowCaster*> candidates;
    std::vector<ResourceHandle<BufferTag>> buffers;
    for (auto& caster : casters) {
        if (caster.punctualCache && (caster.punctualMask & enabledMask) != 0) {
            candidates.push_back(&caster);
            buffers.push_back(caster.vertexBuffer);
            buffers.push_back(caster.indexBuffer);
        }
    }
    std::vector<BufferResourceState> states(buffers.size());
    resources.Buffers().GetStates(buffers, states);

    std::array<uint64_t, kMaxPunctualShadows> meshKeys{};
    std::array<uint32_t, kMaxPunctualShadows> meshCounts{};
    for (size_t candidateIndex = 0; candidateIndex < candidates.size(); ++candidateIndex) {
        auto& caster = *candidates[candidateIndex];
        const uint64_t vertexVersion = states[candidateIndex * 2].contentVersion;
        const uint64_t indexVersion = states[candidateIndex * 2 + 1].contentVersion;
        if (vertexVersion == 0 || indexVersion == 0) {
            caster.punctualCache = false;
            continue;
        }
        uint32_t mask = caster.punctualMask & enabledMask;
        const auto& item = *caster.item;
        uint64_t key = HASH_OFFSET;
        for (const auto handle : {item.Geometry().vertexBuffer, item.Geometry().indexBuffer}) {
            append(key, handle.id);
            append(key, handle.gen);
        }
        append(key, vertexVersion);
        append(key, indexVersion);
        append(key, item.Geometry().indexCount);
        append(key, item.material.doubleSided);
        append(key, static_cast<uint32_t>(item.material.depthBias));
        append(key, std::bit_cast<uint32_t>(item.material.depthBiasSlope));
        appendMatrix(key, caster.world);
        while (mask != 0) {
            const auto index = std::countr_zero(mask);
            meshKeys[index] += key;
            ++meshCounts[index];
            mask &= mask - 1;
        }
    }

    // タイル再割当・資源の更新・キャスター変更を検知した場合は先に静的深度を描き直す。
    for (size_t index = 0; index < views.size(); ++index) {
        if (meshCounts[index] == 0) {
            continue;
        }
        const auto& view = views[index];
        const uint32_t tileX = view.viewportX / view.viewportSize;
        const uint32_t tileY = view.viewportY / view.viewportSize;
        if (tileX >= PUNCTUAL_SHADOW_TILES_PER_SIDE || tileY >= PUNCTUAL_SHADOW_TILES_PER_SIDE) {
            continue;
        }
        const uint32_t physicalTile = tileY * PUNCTUAL_SHADOW_TILES_PER_SIDE + tileX;
        const uint32_t tileBit = 1u << physicalTile;
        uint64_t key = HASH_OFFSET;
        append(key, ctx.renderInputs ? ctx.renderInputs->sceneGeneration : 0);
        append(key, resources.Shaders().Version());
        append(key, view.viewportX);
        append(key, view.viewportY);
        append(key, view.viewportSize);
        append(key, std::bit_cast<uint32_t>(view.texelAngularSize));
        appendMatrix(key, view.viewProjection);
        append(key, meshKeys[index]);
        append(key, meshCounts[index]);
        if ((cache.reuseMask & tileBit) == 0 || cache.contentKeys[physicalTile] != key) {
            FBZZ_PROFILE_SCOPE("PunctualStaticShadowCache::Update");
            ctx.renderer.SetRenderTarget(atlas, resources);
            ctx.renderer.SetViewport(view.viewportX, view.viewportY, view.viewportSize, view.viewportSize);
            ctx.renderer.ClearDepthRegion(view.viewportX, view.viewportY, view.viewportSize, view.viewportSize);
            PerFrameCB lightFrame{};
            lightFrame.viewProjection = view.viewProjection;
            lightFrame.view = view.view;
            lightFrame.cameraPos = view.eyePos;
            resources.Update(ctx.handles.frameCB, &lightFrame, sizeof(lightFrame));
            EmitShadowCasters(ctx, casters, static_cast<int>(index), true, view.viewProjection, view.viewportSize,
                ShadowCasterFilter::STATIC_ONLY);
            cache.updateMask |= tileBit;
            cache.contentKeys[physicalTile] = key;
        }
        cache.readyMask |= 1u << index;
        cache.publishedTileMask |= tileBit;
    }
    return depth;
}

} // namespace

void UpdateStaticShadowCascade(RenderPassContext& ctx, const ShadowCascade& cascade, int cascadeIndex,
    const std::vector<ShadowCaster>& casters)
{
    ctx.renderer.SetViewport(cascade.viewportX, cascade.viewportY, cascade.viewportSize, cascade.viewportSize);
    ctx.renderer.ClearDepthRegion(cascade.viewportX, cascade.viewportY, cascade.viewportSize, cascade.viewportSize);
    PerFrameCB frame{};
    frame.viewProjection = cascade.viewProjection;
    frame.view = cascade.view;
    frame.cameraPos = cascade.eyePos;
    frame.isOrthographic = 1.0f;
    frame.cameraPassFlag = 1.0f;
    const auto& h = ctx.handles;
    ctx.resources.Update(h.frameCB, &frame, sizeof(frame));
    EmitShadowCasters(ctx, casters, cascadeIndex, false, cascade.viewProjection,
        cascade.viewportSize, ShadowCasterFilter::STATIC_ONLY);
    SubmitTerrainShadowBatchView(ctx, cascade.frustum, cascade.viewProjection, h.shadowShader, h.defaultPSO,
        h.frameCB, h.objectCB, {}, 0, {}, false, TerrainShadowCasterFilter::STATIC_ONLY);
}

std::array<uint64_t, kMaxShadowCascades> StaticShadowContentKeys(RenderPassContext& ctx,
    const std::vector<ShadowCaster>& casters, uint32_t mask)
{
    const auto append = [](uint64_t& key, uint64_t value) { key = (key ^ value) * 1099511628211ull; };
    auto keys = TerrainShadowCacheContentKeys(ctx, mask);
    for (auto& key : keys) {
        append(key, ctx.resources.Shaders().Version());
        append(key, static_cast<uint64_t>(ctx.settings.rasterGeometryMode));
        append(key, static_cast<uint64_t>(ctx.settings.geometryDrawMode));
    }
    for (const auto& caster : casters) {
        if (!caster.staticCache || (caster.cascadeMask & mask) == 0) {
            continue;
        }
        const auto& item = *caster.item;
        uint64_t meshKey = 14695981039346656037ull;
        for (const auto handle : {item.Geometry().vertexBuffer, item.Geometry().indexBuffer}) {
            append(meshKey, handle.id);
            append(meshKey, handle.gen);
        }
        append(meshKey, item.Geometry().vertexContentVersion);
        append(meshKey, item.Geometry().indexContentVersion);
        append(meshKey, item.Geometry().indexCount);
        append(meshKey, item.material.doubleSided);
        append(meshKey, static_cast<uint32_t>(item.material.depthBias));
        append(meshKey, std::bit_cast<uint32_t>(item.material.depthBiasSlope));
        for (const auto& row : caster.world.m) {
            for (float value : row) {
                append(meshKey, std::bit_cast<uint32_t>(value));
            }
        }
        for (int index = 0; index < kMaxShadowCascades; ++index) {
            if ((caster.cascadeMask & mask) & (1u << index)) {
                append(keys[index], meshKey);
            }
        }
    }
    return keys;
}

void ExecuteShadowPass(RenderPassContext& ctx)
{
    auto& renderer  = ctx.renderer;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;
    const auto& rs  = ctx.settings;

    ctx.staticPunctualShadowCache.readyMask = 0;
    ctx.staticPunctualShadowCache.publishedTileMask = 0;
    ctx.staticPunctualShadowCache.updateMask = 0;

    const int punctualViewCount =
        std::clamp(ctx.Lighting().punctualShadowViewCount, 0, kMaxPunctualShadows);
    const bool hasPunctualAtlas = ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP).IsValid();
    const int cascadeCount = std::clamp(ctx.Lighting().shadowCascadeCount, 1, kMaxShadowCascades);
    const uint32_t updateMask = shadow_visibility_detail::DirectionalUpdateMask(ctx);
    const auto shadowAtlas = ctx.Res().Target(resname::SHADOW_MAP);

    // Spot / Point のアトラスも毎フレームまっさらにしてから始める。スロットの割り当ては
    // フレームごとに変わる (カメラが動けば近い順が入れ替わる) ため、前フレームの深度が
    // 残っていると割り当て直後の 1 フレームだけ別ライトの遮蔽を引いてしまう。
    if (hasPunctualAtlas) {
        renderer.SetRenderTarget(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP), resources);
        renderer.ClearDepth();
    }

    renderer.SetRenderTarget(shadowAtlas, resources);
    renderer.ClearDepth();

    if (!rs.shadowEnabled) {
        return;
    }
    // 影の濃さが 0 のときは面の陰影に深度が一切効かない (`Shadow.hlsli`:
    // `lerp(1 - shadowStrength, 1, factor)` が常に 1 を返す) ため、caster の提出を丸ごと省く。
    // 光芒 (VolumetricLight) は shadowStrength を通さず生の遮蔽を読むため、有効なときは
    // このスキップを行わない。
    // ctx.Lighting().shadowStrength は Directional の設定。Spot / Point は自前のスロットごとの強度を
    // 持つので、こちらが 0 でも描く必要がある。
    const bool needDirectional = (ctx.Lighting().shadowStrength > 0.0f) || rs.volumetricLight.enabled;
    const bool needPunctual    = hasPunctualAtlas && punctualViewCount > 0;
    if (!needDirectional && !needPunctual) {
        return;
    }

    const uint32_t directionalUpdateMask = needDirectional ? updateMask : 0;
    // 復元資源が失効していれば同じ投影に全キャスターを再描画する。
    const auto& baked = ctx.directionalShadowBake;
    const bool restoreStaticDepth = needDirectional && cascadeCount > 1 && resources.Get(baked.depth)
        && resources.Get(baked.restoreShader) && resources.Get(baked.restorePipeline) && resources.Get(ctx.handles.objectCB);
    const size_t bakedCascadeIndex = restoreStaticDepth ? static_cast<size_t>(cascadeCount - 1) : SIZE_MAX;
    const uint32_t bakedCascadeBit = restoreStaticDepth && baked.includesStaticMeshes ? (1u << bakedCascadeIndex) : 0u;
    const auto shadowScene = ctx.renderInputs;
    const auto shadowResourceEpoch = resources.Lifetime().CurrentEpoch();
    const auto shadowResourceFrame = resources.Lifetime().FrameStamp();
    auto& cache = ctx.staticShadowCache;
    const auto cacheAtlas = cache.atlas.IsValid() ? ctx.Res().Target(resname::STATIC_SHADOW_MAP) : ResourceHandle<RenderTargetTag>{};
    const auto staticDepth = cacheAtlas.IsValid() && cacheAtlas == cache.atlas && cacheAtlas != shadowAtlas
        ? resources.RenderTargets().GetDepthTexture(cacheAtlas) : ResourceHandle<TextureTag>{};
    const bool useStaticCache = needDirectional && cache.cascadeMask != 0 && resources.Get(staticDepth)
        && resources.Get(h.depthCopyShader) && resources.Get(h.shadowShader) && resources.Get(h.defaultPSO)
        && resources.Get(h.frameCB) && resources.Get(h.objectCB) && renderer.GetCapabilities().depthRegionClear;
    if (!useStaticCache) {
        cache.cascadeMask = 0;
    }

    // caster の収集はフレームに 1 回だけ
    // シーン走査・GetComponent・bounds 計算・ソートはカスケード間で共有できる。カスケード
    // ごとに違うのは「どの錐台に入るか」だけなので、それを cascadeMask へ畳み込み、描画側は
    // マスクを見て投げるだけにする。収集バッファはフレームをまたいで使い回し、ヒープ確保を
    // 避ける。ShadowPass はレンダースレッド 1 本からしか呼ばれない (RenderGraph 直列実行)。
    static std::vector<ShadowCaster> casters;
    casters.clear();

    // 並び順はカスケードによらず同じなので、ソート基準はカスケード 0 の view でよい。
    const math::Matrix4& sortView = ctx.Lighting().shadowCascades[0].view;
    // Collected caster item pointers retain the same immutable owner through emission, even if a resource hook publishes another snapshot.
    std::shared_ptr<const RenderInputs> spatialSnapshot;
    if (spatial_detail::MeshSpatialQueriesEnabled()) {
        const auto candidates = spatial_detail::CollectShadowCandidates(ctx, directionalUpdateMask);
        spatialSnapshot = candidates.snapshot;
        const auto* validCandidates = candidates.snapshot ? &candidates : nullptr;
        CollectStaticMeshShadowCasters(ctx, directionalUpdateMask, sortView, casters, validCandidates, bakedCascadeBit);
        CollectSkinnedMeshShadowCasters(ctx, directionalUpdateMask, sortView, casters, validCandidates);
    } else {
        CollectStaticMeshShadowCasters(ctx, directionalUpdateMask, sortView, casters, nullptr, bakedCascadeBit);
        CollectSkinnedMeshShadowCasters(ctx, directionalUpdateMask, sortView, casters);
    }

    // 光源に近い順。Hi-Z が後続の遮蔽フラグメントを捨てられるようにする。
    std::stable_sort(casters.begin(), casters.end(),
                     [](const ShadowCaster& a, const ShadowCaster& b) {
                         return a.depthKey < b.depthKey;
                     });

    static std::vector<DirectionalShadowBatchEntry> directionalBatchOrder;
    directionalBatchOrder.clear();
    if (needDirectional && rs.geometryDrawMode == GeometryDrawMode::CPU && rs.gpuInstancing
        && h.shadowInstancedShader.IsValid()) {
        PrepareDirectionalShadowBatchOrder(casters, directionalBatchOrder);
    }

    uint32_t staticCacheViewMask = 0;
    if (cache.cascadeMask != 0) {
        const auto keys = StaticShadowContentKeys(ctx, casters, cache.cascadeMask);
        uint32_t updates = cache.cascadeMask & ~cache.reuseMask;
        for (int index = 0; index < cascadeCount; ++index) {
            const uint32_t bit = 1u << index;
            if ((cache.cascadeMask & bit) != 0 && cache.contentKeys[index] != keys[index]) {
                updates |= bit;
            }
        }
        if (updates != 0) {
            FBZZ_PROFILE_SCOPE("ShadowStaticCache::Update");
            renderer.SetRenderTarget(cacheAtlas, resources);
            for (int index = 0; index < cascadeCount; ++index) {
                if ((updates & (1u << index)) != 0) {
                    UpdateStaticShadowCascade(ctx, ctx.Lighting().shadowCascades[index], index, casters);
                }
            }
        }
        cache.contentKeys = keys;
        cache.updateMask = updates;
        cache.readyMask = cache.cascadeMask;
    }

    const int localViewCount = needPunctual ? punctualViewCount : 0;
    const auto staticPunctualDepth = PrepareStaticPunctualDepth(ctx,
        std::span{ctx.Lighting().punctualShadowViews}.first(localViewCount), casters);
    std::array<int, kMaxShadowCascades> directionalIndices;
    std::array<ShadowCascade, kMaxShadowCascades> directionalViews;
    std::array<PunctualShadowView, kMaxPunctualShadows> punctualViews;
    std::array<InstanceShadowView, kMaxShadowCascades + kMaxPunctualShadows> visibilityViews;
    int directionalViewCount = 0;
    size_t bakedViewIndex = SIZE_MAX;
    for (int index = 0; index < cascadeCount; ++index) {
        if ((directionalUpdateMask & (1u << index)) == 0) {
            continue;
        }
        if (static_cast<size_t>(index) == bakedCascadeIndex) {
            bakedViewIndex = directionalViewCount;
        }
        // The two near cascades retain projected-size LOD for readable branch and canopy shadows.
        directionalIndices[directionalViewCount] = index;
        if (cache.readyMask & (1u << index)) {
            staticCacheViewMask |= 1u << directionalViewCount;
        }
        const auto& view = directionalViews[directionalViewCount] = ctx.Lighting().shadowCascades[index];
        visibilityViews[directionalViewCount++] = {view.frustum, true, index < NEAR_VEGETATION_SHADOW_CASCADES, view.texelWorldSize,
            view.viewProjection, view.viewportX, view.viewportY, view.viewportSize, {}};
    }
    for (int index = 0; index < localViewCount; ++index) {
        const auto& view = punctualViews[index] = ctx.Lighting().punctualShadowViews[index];
        visibilityViews[directionalViewCount + index] = {view.frustum, false, false, 0.0f,
            view.viewProjection, view.viewportX, view.viewportY, view.viewportSize, {}};
    }
    const auto views = std::span{visibilityViews}.first(static_cast<size_t>(directionalViewCount + localViewCount));
    std::vector<ComputeCall> commands;
    std::vector<uint8_t> receipts;
    PreparedInstanceShadowBatch instanceBatch;
    PreparedTerrainShadowBatch terrainBatch;
    const auto dispatch = [&] {
        receipts.resize(commands.size());
        if (!commands.empty()) {
            FBZZ_PROFILE_SCOPE("ShadowVisibility::Dispatch");
            gpu_cull_detail::TryDispatchSequence(renderer, resources, commands, receipts);
        }
        commands.clear();
    };
    const auto depthCurrent = [&] {
        return ctx.occlusionCullingEnabled && ctx.renderInputs == shadowScene
            && shadowResourceEpoch.IsCurrent(resources) && resources.Lifetime().FrameStamp() == shadowResourceFrame;
    };
    const uint32_t hiZViewMask = depthCurrent() ? InstanceShadowOcclusionViewMask(ctx, views) : 0u;
    const uint32_t directionalHiZMask = hiZViewMask & ((1u << directionalViewCount) - 1u);
    const uint32_t punctualHiZMask = hiZViewMask >> directionalViewCount;
    const auto punctualAtlas = ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP);
    const auto drawTiles = [&](ShadowTilePhase phase) {
        const ShadowSelections selections{instanceBatch, terrainBatch, receipts, directionalBatchOrder};
        if (directionalViewCount > 0) {
            uint32_t drawnMask = 0;
            renderer.SetRenderTarget(shadowAtlas, resources);
            for (int i = 0; i < directionalViewCount; ++i) {
                const int before = ctx.statsShadowDrawCalls;
                RenderShadowCascade(ctx, directionalViews[i], directionalIndices[i], i, casters, selections,
                    static_cast<size_t>(i) == bakedViewIndex,
                    (staticCacheViewMask & (1u << i)) != 0 ? staticDepth : ResourceHandle<TextureTag>{}, phase);
                if (before != ctx.statsShadowDrawCalls) {
                    drawnMask |= 1u << i;
                }
            }
            const uint32_t readyHiZMask = drawnMask & directionalHiZMask;
            if (phase == ShadowTilePhase::OCCLUDERS && readyHiZMask != 0 && depthCurrent()) {
                PrepareShadowAtlasHiZ(ctx, shadowAtlas, views.first(directionalViewCount), readyHiZMask);
            }
        }
        if (localViewCount > 0) {
            uint32_t drawnMask = 0;
            renderer.SetRenderTarget(punctualAtlas, resources);
            for (int i = 0; i < localViewCount; ++i) {
                const int before = ctx.statsShadowDrawCalls;
                const auto tileDepth = (ctx.staticPunctualShadowCache.readyMask & (1u << i)) != 0
                    ? staticPunctualDepth : ResourceHandle<TextureTag>{};
                RenderPunctualShadowView(ctx, punctualViews[i], i, static_cast<size_t>(directionalViewCount + i),
                    casters, selections, tileDepth, phase);
                if (before != ctx.statsShadowDrawCalls) {
                    drawnMask |= 1u << i;
                }
            }
            const uint32_t readyHiZMask = drawnMask & punctualHiZMask;
            if (phase == ShadowTilePhase::OCCLUDERS && readyHiZMask != 0 && depthCurrent()) {
                PrepareShadowAtlasHiZ(ctx, punctualAtlas, views.subspan(directionalViewCount), readyHiZMask);
            }
        }
    };

    const bool useHiZ = hiZViewMask != 0;
    {
        FBZZ_PROFILE_SCOPE("ShadowVisibility::Prepare");
        if (!useHiZ) {
            instanceBatch = PrepareInstanceShadowBatch(ctx, views, commands);
        }
        terrainBatch = PrepareTerrainShadowBatch(ctx, views, commands, bakedViewIndex);
    }
    dispatch();
    if (useHiZ) {
        drawTiles(ShadowTilePhase::OCCLUDERS);
        if (!depthCurrent()) {
            for (auto& view : views) {
                view.hierarchy = {};
            }
        }
        instanceBatch = PrepareInstanceShadowBatch(ctx, views, commands);
        dispatch();
    }
    drawTiles(useHiZ ? ShadowTilePhase::INSTANCES : ShadowTilePhase::ALL);

    // 後続パスがビューポートを RT 全体だと仮定してよいよう、タイル絞りを解除しておく。
    // SetRenderTarget を経由しない描画がこの直後に来ても壊れないようにする保険。
    const uint32_t atlasResolution = (std::max)(rs.shadow.mapResolution, 1u);
    renderer.SetViewport(0, 0, atlasResolution, atlasResolution);
}


void ShadowPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // Directional の CSM と Spot / Point のアトラスを 1 パスで描く。caster の収集と
    // ソートを両者で共有するので、分けるとシーン走査が丸ごと 2 回になる。
    builder.Write(resname::SHADOW_MAP).Write(resname::PUNCTUAL_SHADOW_MAP);
    if (ctx.staticShadowCache.atlas.IsValid()) {
        builder.ReadWrite(resname::STATIC_SHADOW_MAP);
    }
    if (ctx.staticPunctualShadowCache.atlas.IsValid()) {
        builder.ReadWrite(resname::STATIC_PUNCTUAL_SHADOW_MAP);
    }
}

void ShadowPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.settings.shadowEnabled) {
        return;
    }
    const auto& h = ctx.handles;
    const auto& registry = ctx.resourceRegistry;
    std::vector<ResourceHandle<RenderTargetTag>> targets;
    for (const auto name : {resname::SHADOW_MAP, resname::PUNCTUAL_SHADOW_MAP, resname::STATIC_SHADOW_MAP,
                            resname::STATIC_PUNCTUAL_SHADOW_MAP}) {
        const auto target = registry.Target(name);
        if (target.IsValid()) {
            targets.push_back(target);
        }
    }
    const auto request = [&](ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) {
        for (const auto target : targets) {
            RequestDrawPipeline(sink, shader, state, target);
        }
    };
    // 地形の影・静的深度の復元・ベイク深度の復元は、メッシュと無関係の固定の組み合わせ。
    request(h.shadowShader, h.defaultPSO);
    request(h.depthCopyShader, h.defaultPSO);
    const auto& baked = ctx.directionalShadowBake;
    RequestDrawPipeline(sink, baked.restoreShader, baked.restorePipeline, registry.Target(resname::SHADOW_MAP));
    if (!ctx.renderInputs) {
        return;
    }
    // 地形・配置物の影は、それぞれの描画関数が引く固有のシェーダーを持つ。
    RequestTerrainShadowPipelines(sink, ctx, h.defaultPSO, targets);
    RequestInstanceShadowPipelines(sink, ctx, targets);
    RequestFiberShadowPipelines(sink, ctx, targets);
    const bool meshlets = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && ctx.renderer.SupportsMeshShaders();

    // メッシュ影は材質の PSO 記述 (両面・深度バイアス) と、切り抜き・スキンの別で組み合わせが決まる。
    // 集計してから 1 種類ずつ要求し、物体数に比例して要求を出さない。
    using VariantKey = std::tuple<bool, int32_t, float, bool, bool>;
    std::set<VariantKey> variants;
    const auto& input = *ctx.renderInputs;
    for (const auto& object : input.Objects()) {
        if (!MatchesView(ctx, object) || !object.castShadows || !object.colorEligible) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || item.material.capabilities.blend != renderer::BlendMode::OPAQUE_BLEND) {
                continue;
            }
            const bool masked = item.material.alphaCutoff > 0.0f || ReadShadowWindStrength(item.material) > 0.0f;
            variants.emplace(item.material.doubleSided, item.material.depthBias, item.material.depthBiasSlope,
                             masked, object.skinned);
        }
    }
    for (const auto& [doubleSided, depthBias, depthBiasSlope, masked, skinned] : variants) {
        const auto materialState = GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND, doubleSided,
            depthBias, depthBiasSlope, false);
        if (meshlets) {
            // メッシュシェーダー経路は TryPrepareMeshletDraw が元の描画命令の PSO 記述を引き継ぐ。
            for (const auto target : targets) {
                RequestMeshletPipeline(sink, ctx.resources, masked ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW,
                                       materialState, target);
            }
        }
        if (masked) {
            const auto& maskedShadow = MaskedShadows(ctx.resources);
            request(skinned ? maskedShadow.shaders[2] : maskedShadow.shaders[0], materialState);
            if (ctx.settings.gpuInstancing && !skinned) {
                request(maskedShadow.shaders[1], materialState);
            }
            continue;
        }
        if (skinned) {
            request(h.shadowSkinnedShader, materialState);
            continue;
        }
        // 深度だけの高速な PSO は CPU 描画の静的メッシュだけが引く。それ以外は材質の PSO 記述で描く。
        request(h.shadowShader, GetOrCreateOpaqueShadowPSO(ctx.resources, doubleSided, depthBias, depthBiasSlope));
        request(h.shadowShader, materialState);
        if (ctx.settings.gpuInstancing) {
            request(h.shadowInstancedShader, materialState);
            request(h.shadowInstancedShader, GetOrCreateOpaqueShadowPSO(ctx.resources, doubleSided, depthBias, depthBiasSlope));
        }
    }
}

void ShadowPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteShadowPass(ctx);
}
} // namespace fbzz::renderer
