/// @file    ShadowPass.cpp
/// @brief   影パスの実行順 (カスケード・Spot / Point のアトラスを 1 パスで描く)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 1 枚の深度テクスチャを 2x2 のタイルへ分け、カスケードごとに別タイルへ描き込む
/// @note (アトラス)。カスケードの分割位置・行列・タイル矩形は RenderSystem が
/// @note RenderPassContext::shadowCascades へ組み立て済みで、このパスは
/// @note 「caster を 1 回だけ集める → 静的キャッシュを更新する → タイルごとに提出する」を行う。
/// @note 役割ごとの分割先: ShadowCasterCollection.cpp (収集) / ShadowCasterSubmission.cpp (提出) /
/// @note ShadowTileRenderer.cpp (タイル描画) / StaticShadowCache.cpp (静的深度) / ShadowPipelineRequests.cpp (PSO 要求)。
#include "ShadowCaster.hpp"
#include "ShadowCasterVisibility.hpp"
#include "ShadowTileRenderer.hpp"
#include "StaticShadowCache.hpp"
#include "../RenderScenePassHelpers.hpp"
#include "../Instancing/InstanceShadowBatch.hpp"
#include "../Surfaces/TerrainShadowBatch.hpp"
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include "../../../Frame/Visibility/RenderSceneSpatialQueries.hpp"
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowPass.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace fbzz::renderer {

void ExecuteShadowPass(RenderPassContext& ctx)
{
    using namespace shadow_detail;
    auto& renderer  = ctx.commands;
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
        && resources.Get(h.frameCB) && resources.Get(h.objectCB) && ctx.info.GetCapabilities().depthRegionClear;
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
        const ShadowCasterCollector collector(ctx, directionalUpdateMask, sortView, validCandidates, bakedCascadeBit);
        collector.CollectStatic(casters);
        collector.CollectSkinned(casters);
    } else {
        const ShadowCasterCollector collector(ctx, directionalUpdateMask, sortView, nullptr, bakedCascadeBit);
        collector.CollectStatic(casters);
        collector.CollectSkinned(casters);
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
    UpdateStaticDirectionalShadowDepth(ctx, casters, cacheAtlas, cascadeCount);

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
        const ShadowTileRenderer tiles(ctx, casters, selections);
        if (directionalViewCount > 0) {
            uint32_t drawnMask = 0;
            renderer.SetRenderTarget(shadowAtlas, resources);
            for (int i = 0; i < directionalViewCount; ++i) {
                const int before = ctx.statsShadowDrawCalls;
                tiles.DrawCascade(directionalViews[i], directionalIndices[i], i,
                    static_cast<size_t>(i) == bakedViewIndex,
                    (staticCacheViewMask & (1u << i)) != 0 ? staticDepth : ResourceHandle<TextureTag>{}, phase);
                if (before != ctx.statsShadowDrawCalls) {
                    drawnMask |= 1u << i;
                }
            }
            const uint32_t readyHiZMask = drawnMask & directionalHiZMask;
            if (phase == ShadowTilePhase::OCCLUDERS && readyHiZMask != 0 && depthCurrent()) {
                ShadowTileRenderer::PrepareAtlasHiZ(ctx, shadowAtlas, views.first(directionalViewCount), readyHiZMask);
            }
        }
        if (localViewCount > 0) {
            uint32_t drawnMask = 0;
            renderer.SetRenderTarget(punctualAtlas, resources);
            for (int i = 0; i < localViewCount; ++i) {
                const int before = ctx.statsShadowDrawCalls;
                const auto tileDepth = (ctx.staticPunctualShadowCache.readyMask & (1u << i)) != 0
                    ? staticPunctualDepth : ResourceHandle<TextureTag>{};
                tiles.DrawPunctualView(punctualViews[i], i, static_cast<size_t>(directionalViewCount + i), tileDepth, phase);
                if (before != ctx.statsShadowDrawCalls) {
                    drawnMask |= 1u << i;
                }
            }
            const uint32_t readyHiZMask = drawnMask & punctualHiZMask;
            if (phase == ShadowTilePhase::OCCLUDERS && readyHiZMask != 0 && depthCurrent()) {
                ShadowTileRenderer::PrepareAtlasHiZ(ctx, punctualAtlas, views.subspan(directionalViewCount), readyHiZMask);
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

void ShadowPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteShadowPass(ctx);
}
} // namespace fbzz::renderer
