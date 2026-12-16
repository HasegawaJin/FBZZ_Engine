/// @file    RenderDebugPublish.cpp
/// @brief   ビューのパス計測と描画統計を、デバッグオーバーレイのスナップショットへ詰めて公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 描画状態 (RenderViewResources) を読むので Features に置く。表示側 (RenderDebugOverlay) は RHI で、この型を知らない。
#include <Graphics/Features/Pipeline/View/RenderDebugPublish.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::renderer {

void PublishRenderDebugView(const RenderViewInputs& context, const RenderPassOutputs& out, const IGpuProfiler& profiler,
    const RenderViewResources& view, bool graphExecuted)
{
    // このビューの描画結果の統計 (パスごとの時間・描画数・カリング数など) をまとめて、デバッグ表示 (オーバーレイ) へ渡す。
    // 画面にどう効くか: 開発中にフレームの負荷や、どのパスに時間がかかっているかを画面上で見られる。ゲームの絵には影響しない。
    // 呼ばれる時期: ビューの描画が終わった後、1 ビューにつき 1 回。graphExecuted は描画グラフが実際に実行されたかどうか。
    const auto& pipeline = view.pipeline;
    FBZZ_PROFILE_SCOPE("RenderSystem::DebugSnapshot");
    // スナップショット (ある瞬間の状態の写し) を作り、描画先テクスチャ・画面サイズ・描画計画の説明を入れる。
    RenderDebugOverlay::Snapshot dbgSnap;
    // HDR・LDR はグラフが所有する一時資源。グラフの後に ImGui が読むので、他のビューと領域を共有しない専用ヒープの資源だけを渡す。
    // (パスビューアが有効なとき ViewTransients が共有から外す。共有ヒープの資源は次のビューに上書きされるので、渡さない。)
    const auto& transients = pipeline.Transients();
    dbgSnap.hdrRT           = transients.FindPersistentTarget(resname::HDR);
    dbgSnap.ldrRT           = transients.FindPersistentTarget(resname::LDR);
    dbgSnap.gbufferRT       = view.gbuffer;
    dbgSnap.width           = view.width;
    dbgSnap.height          = view.height;
    dbgSnap.planDescription = pipeline.LastPlanDescription();
    // CPU 側のパスごとの所要時間 (ミリ秒) を詰める。
    for (const auto& profile : pipeline.LastReport().profiles) {
        dbgSnap.passTimings.push_back({ profile.name, profile.cpuMilliseconds });
        // 視錐台を CPU と GPU のどちらで判定したかで変わるメッシュ判定パスの CPU 時間は、Stats で並べるため別にも持たせる。
        if (profile.name == CULL_OCCLUDED_MESHES) {
            dbgSnap.renderStats.meshCullCpuMs = profile.cpuMilliseconds;
        }
    }

    // 遅延値は出自を保持し、別ビュー・旧 Plan・再生成前の資源へ帰属させない。
    // GPU の計測は数フレーム遅れて届くため、どのビュー・どの世代の計測かを一緒に持たせ、別のビューの値と混ざらないようにする。
    dbgSnap.gpuCurrentView = graphExecuted ? pipeline.LastGpuProfilerView() : GpuProfilerViewMetadata{};
    dbgSnap.gpuProfiler = profiler.GpuProfGetSnapshot();
    // 取得できなかった値・異常な値 (非数や負の値)・別のフレームやデバイス世代の値・別のビューの値を取り除く。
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

    // 描画統計: オブジェクト数、カリング (見えないものを描かない処理) で除いた数、描画命令の数、頂点数・三角形数、スキニング (骨でメッシュを変形する処理) や影、インスタンシング (同じ物をまとめて描く) の統計をコピーする。
    dbgSnap.renderStats.totalObjects    = out.stats.totalObjects;
    dbgSnap.renderStats.frustumCulled   = out.stats.frustumCulled;
    dbgSnap.renderStats.occlusionCulled = out.stats.occlusionCulled;
    dbgSnap.renderStats.frustumCullingEnabled = context.frustumCullingEnabled;
    dbgSnap.renderStats.occlusionCullingEnabled = context.occlusionCullingEnabled;
    dbgSnap.renderStats.distanceCulled    = out.stats.distanceCulled;
    dbgSnap.renderStats.smallObjectCulled = out.stats.smallObjectCulled;
    dbgSnap.renderStats.gpuVisibilityUnknownObjects = out.stats.gpuVisibilityUnknownObjects;
    dbgSnap.renderStats.gpuVisibilityEstimatedObjects = out.stats.gpuVisibilityEstimatedObjects;
    dbgSnap.renderStats.drawCalls       = out.stats.drawCalls;
    dbgSnap.renderStats.vertexCount     = out.stats.vertexCount;
    dbgSnap.renderStats.triangleCount   = out.stats.triangleCount;
    dbgSnap.renderStats.gpuDeterminedDrawCalls = out.stats.gpuDeterminedDrawCalls;
    dbgSnap.renderStats.skinningVertexCount = out.stats.skinningVertexCount;
    dbgSnap.renderStats.skinningDispatchCount = out.stats.skinningDispatchCount;
    dbgSnap.renderStats.skinningPaletteUploadBytes = out.stats.skinningPaletteUploadBytes;
    dbgSnap.renderStats.skinningPaletteUploads = out.stats.skinningPaletteUploads;
    dbgSnap.renderStats.skinningDemandMode = out.stats.skinningDemandMode;
    dbgSnap.renderStats.skinningDemandCandidates = out.stats.skinningDemandCandidates;
    dbgSnap.renderStats.skinningDemandRequired = out.stats.skinningDemandRequired;
    dbgSnap.renderStats.skinningDemandPrepared = out.stats.skinningDemandPrepared;
    dbgSnap.renderStats.skinningDemandSubmitted = out.stats.skinningDemandSubmitted;
    dbgSnap.renderStats.skinningDemandSkipped = out.stats.skinningDemandSkipped;
    dbgSnap.renderStats.shadowDrawCalls     = out.stats.shadowDrawCalls;
    dbgSnap.renderStats.staticShadowUpdateMask = out.staticShadowCache.updateMask;
    dbgSnap.renderStats.staticShadowReadyMask = out.staticShadowCache.readyMask;
    dbgSnap.renderStats.shadowTriangleCount = out.stats.shadowTriangleCount;
    dbgSnap.renderStats.instancedBatches    = out.stats.instancedBatches;
    dbgSnap.renderStats.instancedDrawsSaved = out.stats.instancedDrawsSaved;

    // 完成したスナップショットを、デバッグ表示へ渡す。パスビューアが有効かどうかも伝える。
    RenderDebugOverlay::UpdateSnapshot(dbgSnap, context.settings.graph.passViewerEnabled);
}

} // namespace fbzz::renderer
