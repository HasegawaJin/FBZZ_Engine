/// @file    ShadowTileRenderer.cpp
/// @brief   影アトラスのタイル描画 (カスケード・Spot / Point)、静的深度の復元、タイル範囲の Hi-Z 作成。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ShadowTileRenderer.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer::shadow_detail {

namespace {

struct BakedDepthRestoreConstants {
    math::Matrix4 cascadeToBakeClip;  ///< カスケード空間からベイク先のクリップ空間への変換。
    math::Vector4 sampling;  ///< サンプリングのパラメーター。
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

}

void ShadowTileRenderer::PrepareAtlasHiZ(RenderPassContext& ctx, ResourceHandle<RenderTargetTag> atlas,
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
    const auto hierarchy = BuildGpuHiZ(ctx.commands, ctx.info, ctx.resources, atlas, left, top, right - left, bottom - top);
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

ShadowTileRenderer::ShadowTileRenderer(RenderPassContext& ctx, const std::vector<ShadowCaster>& casters,
    const ShadowSelections& selections)
    : m_ctx(ctx)
    , m_casters(casters)
    , m_selections(selections)
{
}

/// @note casters は全カスケード共通のソート済み配列。ここでは cascadeMask で絞って投げるだけ。
void ShadowTileRenderer::DrawCascade(const ShadowCascade& cascade, int cascadeIndex, size_t selectionIndex,
    bool usesBakedStaticDepth, ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase) const
{
    RenderPassContext& ctx = m_ctx;
    const auto& casters = m_casters;
    const auto& selections = m_selections;
    // このカスケードのタイルへビューポートを絞る。SetRenderTarget はビューポートを
    // RT 全体へ戻すため、必ずその後に呼ぶ。
    ctx.commands.SetViewport(cascade.viewportX, cascade.viewportY,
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

/// @note カスケードとの違いはビューポートと行列の出どころだけで、提出の流れは同一。
void ShadowTileRenderer::DrawPunctualView(const PunctualShadowView& view, int viewIndex, size_t selectionIndex,
    ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase) const
{
    RenderPassContext& ctx = m_ctx;
    const auto& casters = m_casters;
    const auto& selections = m_selections;
    ctx.commands.SetViewport(view.viewportX, view.viewportY,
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

} // namespace fbzz::renderer::shadow_detail
