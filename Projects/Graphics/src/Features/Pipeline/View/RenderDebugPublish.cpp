/// @file    RenderDebugPublish.cpp
/// @brief   ビューのパス計測と描画統計を、デバッグオーバーレイのスナップショットへ詰めて公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 描画状態 (RenderViewResources) を読むので Features に置く。表示側 (RenderDebugOverlay) は RHI で、この型を知らない。
#include <Graphics/Features/Pipeline/View/RenderDebugPublish.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::renderer {

void PublishRenderDebugView(const RenderPassContext& context, const IGpuProfiler& profiler,
    const RenderViewResources& view, bool graphExecuted)
{
    const auto& pipeline = view.pipeline;
    FBZZ_PROFILE_SCOPE("RenderSystem::DebugSnapshot");
    RenderDebugOverlay::Snapshot dbgSnap;
    dbgSnap.hdrRT           = view.hdr;
    dbgSnap.ldrRT           = view.ldr;
    dbgSnap.selectionMaskRT = view.selectionMask;
    dbgSnap.outlineRT       = view.outline;
    dbgSnap.gbufferRT       = view.gbuffer;
    dbgSnap.width           = view.width;
    dbgSnap.height          = view.height;
    dbgSnap.planDescription = pipeline.LastPlanDescription();
    for (const auto& profile : pipeline.LastReport().profiles) {
        dbgSnap.passTimings.push_back({ profile.name, profile.cpuMilliseconds });
    }

    // 遅延値は出自を保持し、別ビュー・旧 Plan・再生成前の資源へ帰属させない。
    dbgSnap.gpuCurrentView = graphExecuted ? pipeline.LastGpuProfilerView() : GpuProfilerViewMetadata{};
    dbgSnap.gpuProfiler = profiler.GpuProfGetSnapshot();
    std::erase_if(dbgSnap.gpuProfiler.passes, [&](const auto& gp) {
        return !gp.available || !std::isfinite(gp.gpuMs) || gp.gpuMs < 0.0
            || gp.physicalFrameSerial != dbgSnap.gpuProfiler.physicalFrameSerial
            || gp.deviceEpoch != dbgSnap.gpuProfiler.deviceEpoch
            || !IsGpuProfilerViewCompatible(gp.metadata, dbgSnap.gpuCurrentView, 8u);
    });
    dbgSnap.gpuProfiler.available = dbgSnap.gpuProfiler.available && !dbgSnap.gpuProfiler.passes.empty();
    for (const auto& gp : dbgSnap.gpuProfiler.passes) {
        dbgSnap.gpuPassTimings.push_back({ gp.name, gp.gpuMs });
    }

    dbgSnap.renderStats.totalObjects    = context.statsTotalObjects;
    dbgSnap.renderStats.frustumCulled   = context.statsFrustumCulled;
    dbgSnap.renderStats.occlusionCulled = context.statsOcclusionCulled;
    dbgSnap.renderStats.frustumCullingEnabled = context.frustumCullingEnabled;
    dbgSnap.renderStats.occlusionCullingEnabled = context.occlusionCullingEnabled;
    dbgSnap.renderStats.distanceCulled    = context.statsDistanceCulled;
    dbgSnap.renderStats.smallObjectCulled = context.statsSmallObjectCulled;
    dbgSnap.renderStats.gpuVisibilityUnknownObjects = context.statsGpuVisibilityUnknownObjects;
    dbgSnap.renderStats.drawCalls       = context.statsDrawCalls;
    dbgSnap.renderStats.vertexCount     = context.statsVertexCount;
    dbgSnap.renderStats.triangleCount   = context.statsTriangleCount;
    dbgSnap.renderStats.skinningVertexCount = context.statsSkinningVertexCount;
    dbgSnap.renderStats.skinningDispatchCount = context.statsSkinningDispatchCount;
    dbgSnap.renderStats.skinningPaletteUploadBytes = context.statsSkinningPaletteUploadBytes;
    dbgSnap.renderStats.skinningPaletteUploads = context.statsSkinningPaletteUploads;
    dbgSnap.renderStats.skinningDemandMode = context.statsSkinningDemandMode;
    dbgSnap.renderStats.skinningDemandCandidates = context.statsSkinningDemandCandidates;
    dbgSnap.renderStats.skinningDemandRequired = context.statsSkinningDemandRequired;
    dbgSnap.renderStats.skinningDemandPrepared = context.statsSkinningDemandPrepared;
    dbgSnap.renderStats.skinningDemandSubmitted = context.statsSkinningDemandSubmitted;
    dbgSnap.renderStats.skinningDemandSkipped = context.statsSkinningDemandSkipped;
    dbgSnap.renderStats.shadowDrawCalls     = context.statsShadowDrawCalls;
    dbgSnap.renderStats.staticShadowUpdateMask = context.staticShadowCache.updateMask;
    dbgSnap.renderStats.staticShadowReadyMask = context.staticShadowCache.readyMask;
    dbgSnap.renderStats.shadowTriangleCount = context.statsShadowTriangleCount;
    dbgSnap.renderStats.instancedBatches    = context.statsInstancedBatches;
    dbgSnap.renderStats.instancedDrawsSaved = context.statsInstancedDrawsSaved;

    RenderDebugOverlay::UpdateSnapshot(dbgSnap, context.settings.passViewerEnabled);
}

} // namespace fbzz::renderer
