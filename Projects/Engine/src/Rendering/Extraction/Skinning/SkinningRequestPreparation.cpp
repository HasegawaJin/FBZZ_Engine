/// @file    SkinningRequestPreparation.cpp
/// @brief   コンピュートスキニングの要求準備の入口 — ボーン変形を 1 フレームに 1 回だけ計算して共有する。
/// @author  Hasegawa Jin
/// @date    2026-08-14

/// @note 静的頂点と同じレイアウトを共有し、入力や GPU 書き込みが未対応なら頂点シェーダーへ戻す。
/// @note 旧 SceneSkinningComputePass.cpp。Graphics の実行は変えず、準備を役割ごとの翻訳単位へ分け、入力を SkinningPreparationInputs に切り出した。
#include "SkinningPreparationInternal.hpp"
#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <Graphics/RHI/Geometry/SkinningPolicy.hpp>
#include <Engine/Scene/Animation/BoneBakeRuntime.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <vector>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>

namespace fbzz::scene {

namespace skinning_preparation_detail {

namespace {

/// @note パス終了時に現在のスレッドの保持容量を計測し、容量と要求件数の計測を締めてから行データを公開する。
class SignatureScratchPassGauge {
public:
    explicit SignatureScratchPassGauge(AnimationSkinningCpuRow* trace):m_trace(trace){}
    ~SignatureScratchPassGauge()
    {
        if(!m_trace) {
            return;
        }
        const auto metrics=skinning_signature_detail::CurrentSignatureScratchMetrics();
        m_trace->signatureScratchRetainedPayloadBytes=metrics.payloadBytes;
        m_trace->signatureScratchRetainedStorageBytes=metrics.storageBytes;
        m_trace->signatureScratchRetainedPointerPayloadBytes=metrics.pointerPayloadBytes;
        m_trace->signatureScratchSlotsAtPassEnd=metrics.slots;
    }
    SignatureScratchPassGauge(const SignatureScratchPassGauge&)=delete;
    SignatureScratchPassGauge& operator=(const SignatureScratchPassGauge&)=delete;
private:
    AnimationSkinningCpuRow* m_trace;
};

/// @note GPU_POSE_SHARED の Animator に、再生の可否と資源の所有者を伝える。
/// @note 再生できない場合は、描画前に CPU パレットを復旧する。
void PrepareBoneBakeAnimators(SkinningPreparationInputs& inputs, bool replayAvailable)
{
    auto& resources = inputs.resources;

    std::vector<EntityID> restoreCpuActors;
    for (EntityID id : inputs.scene.GetEntities<AnimatorComponent>()) {
        auto* animator = inputs.scene.GetComponent<AnimatorComponent>(id);
        if (!animator || animator->boneBakeMode != static_cast<int>(BoneBakeMode::GPU_POSE_SHARED)) {
            continue;
        }
        // 画面外の個体は CPU パレットを省き、再生に失敗した直後に可視になった個体は描画前に復旧する。
        animator->boneBake.gpuReady = replayAvailable;
        animator->boneBake.gpuOwner = resources.GetInstanceId();
        animator->boneBake.gpuEpoch = resources.Lifetime().CurrentEpoch();
        if (!replayAvailable && animator->boneBake.cpuDeferred) {
            restoreCpuActors.push_back(id);
        }
    }
    // 復元で描画実行器へ入る場合に備え、コンポーネント配列の参照をまたがせず ID を保持する。
    for (EntityID id : restoreCpuActors)
        if (auto* animator = inputs.scene.GetComponent<AnimatorComponent>(id)) {
            MaterializeBoneBakeCpu(*animator, resources, true);
        }
}

/// @note 準備した要求を Graphics の実行入口へ渡す。GPU 計測ビューはグラフに先行する独立したものを使う。
/// @note ボーンベイクの再生要求を先に解決し、続けて頂点スキニングの要求を実行する。
void DispatchSkinningRequests(SkinningPassState& pass)
{
    auto& inputs = pass.inputs;
    auto& resources = inputs.resources;
    auto& skinCpu = pass.skinCpu;
    auto& bakeRequests = pass.bakeRequests;

    {
        FBZZ_PROFILE_SCOPE("RenderSystem::SkinningDispatch");
        // グラフに先行するスキニングには独立した計測ビューを使い、発行した GPU 命令の時間だけを記録する。
        renderer::GpuProfilerViewMetadata skinView;
        skinView.applicationFrameSerial = resources.Lifetime().FrameStamp();
        skinView.sceneGeneration = inputs.scene.GetRenderSceneGeneration();
        skinView.resourceEpoch = resources.Lifetime().CurrentEpoch().GetGeneration(); // 診断表示用の値。照合には使わない。
        skinView.width = inputs.renderer.GetWidth();
        skinView.height = inputs.renderer.GetHeight();
        const uint64_t profilerSyncStart = skinCpu.Mark();
        const bool skinProfile = inputs.renderer.GpuProfRecordView(skinView);
        skinCpu.row.profilerSyncNs += skinCpu.Elapsed(profilerSyncStart);
        const bool splitTrace = skinProfile && AnimationGpuTraceRequested();
        if (skinProfile && !splitTrace) {
            inputs.renderer.GpuProfBeginPass("AnimationSkinningCompute");
        }
        if (splitTrace && !bakeRequests.empty()) {
            inputs.renderer.GpuProfBeginPass("BakedBoneReplay");
        }
        const uint64_t replayCpuStart = skinCpu.Mark();
        PrepareBakedSkinningRequests(inputs.legacyContext, inputs.legacyOutputs, bakeRequests);
        skinCpu.row.replaySubmitNs += skinCpu.Elapsed(replayCpuStart);
        if (splitTrace && !bakeRequests.empty()) {
            inputs.renderer.GpuProfEndPass("BakedBoneReplay");
        }
        if (splitTrace) {
            inputs.renderer.GpuProfBeginPass("VertexSkinningCompute");
        }
        const uint64_t vertexCpuStart = skinCpu.Mark();
        renderer::ExecuteSkinningRequests(renderer::ViewCore{inputs.legacyContext}, inputs.legacyOutputs);
        skinCpu.row.vertexSubmitNs += skinCpu.Elapsed(vertexCpuStart);
        if (splitTrace) {
            inputs.renderer.GpuProfEndPass("VertexSkinningCompute");
        }
        if (skinProfile) {
            if (!splitTrace) {
                inputs.renderer.GpuProfEndPass("AnimationSkinningCompute");
            }
            inputs.renderer.GpuProfEndRecordedView();
        }
    }
}

/// @note 1 つの Renderer の準備を段階順に進める。各段階が DONE を返したら、その Renderer の準備を終える。
void PrepareRenderer(SkinningPassState& pass, RendererStep& step)
{
    auto* trace = pass.trace;
    auto& skinCpu = pass.skinCpu;

    // 描画対象の判定、姿勢の解決、出力配列の用意、読み取り対象のバッファ列挙。
    if (BeginRenderer(pass, step) == StageResult::DONE) {
        return;
    }

    // 記録済みの出力が使えるなら、バッファ状態の待機なしで再利用する。
    if (TryReuseRecordedOutput(pass, step) == StageResult::DONE) {
        return;
    }

    // バッファ状態を読み、待機中の Scene・資源の変化を検証して姿勢を取り直す。
    if (ResumeAfterBufferRead(pass, step) == StageResult::DONE) {
        return;
    }

    // 準備済みチケットの提出・再利用と、直接照合による再利用。
    if (ResolveTicketReuse(pass, step) == StageResult::DONE) {
        return;
    }

    // ここから完全な準備。内容シグネチャの作業領域はこの Renderer の終わりまで借りる。
    if (!pass.fullPreparationMarker) {
        profiler::Profiler::PushMarker({"RenderSystem::SkinningFullPreparation", "Rendering"});
        pass.fullPreparationMarker = true;
    }
    const uint64_t signatureAcquireStart=trace?skinCpu.Mark():0;
    skinning_signature_detail::SignatureScratchLease signatureScratch(trace);
    step.content = &signatureScratch.Words();
    if(trace){
        trace->signatureScratchAcquireNs+=skinCpu.Elapsed(signatureAcquireStart);
        ++trace->signatureScratchAcquireCalls;
        ++trace->signatureClockPairCount;
    }

    // 現在の入力から内容シグネチャを作り、公開済みの内容と一致するなら再利用する。
    if (MatchFullSignature(pass, step) == StageResult::DONE) {
        return;
    }

    // パレット・出力バッファ・スキニング要求を作り、公開状態を更新する。
    BuildSkinningRequests(pass, step);
}

}

} // namespace skinning_preparation_detail

void ExecuteSkinningComputePass(RenderViewInputs& ctx, renderer::RenderPassOutputs& out, renderer::IRenderer& device)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::SkinningCompute");
    AnimationSkinningCpuFrame skinCpu(ctx.resources.Lifetime().FrameStamp(),ctx.scene.GetRenderSceneGeneration(),ctx.resources.Lifetime().CurrentEpoch().GetGeneration(),ctx.resources.GetInstanceId());
    auto* trace=skinCpu.TraceRow();
    skinning_demand_detail::SceneDemandSnapshot demand;
    if(trace) {
        // 開始時のスナップショットは診断専用であり、省略・公開・資源寿命の判定には使わない。
        demand=skinning_demand_detail::ObserveSceneDemand(ctx);
        trace->demandScopeActive=demand.scopeActive;
        trace->sceneObjectCount=demand.sceneObjects;
        trace->sceneAnimatorComponentCount=demand.animatorComponents;
        trace->sceneSkinnedRendererComponentCount=demand.skinnedRendererComponents;
        trace->activeManagedScriptEntries=demand.activeManagedScriptEntries;
        trace->activeReflectionProbes=demand.activeReflectionProbes;
        trace->activeReflectionSceneProbes=demand.activeReflectionSceneProbes;
        trace->activeLightProbeVolumes=demand.activeLightProbeVolumes;
        trace->activeLightProbeBakeConsumers=demand.activeLightProbeBakeConsumers;
        trace->activeInstancedComponents=demand.activeInstancedComponents;
    }
    skinning_preparation_detail::SignatureScratchPassGauge scratchGauge(trace);
    renderer::skinning_trace_detail::RequestCounterScope requestTrace(trace?&trace->requests:nullptr);
    if(trace){
        const uint64_t probe=skinCpu.Mark();
        trace->signatureClockProbeNs=skinCpu.Elapsed(probe);
    }
    if (AnimationGpuTraceRequested()) {
        CaptureAnimationGpuWork(device.GpuProfGetSnapshot());
    }
    // 準備が読み書きする参照を、文脈から切り出して束ねる。以降の準備はこの束を受け取る。
    skinning_preparation_detail::SkinningPreparationInputs inputs{ctx.scene, device, ctx.resources,
        ctx.resources.Lifetime().AcquireOwnedSystem<renderer::SkinningComputeResources>(),
        ctx.skinningRequests, ctx.skinningMatrices, out.skinningExecuted, out.skinningBatchReceipt,
        out.stats.skinningDemandMode, out.stats.skinningDemandRequired, out.stats.skinningDemandCandidates,
        out.stats.skinningDemandPrepared, out.stats.skinningDemandSkipped, out.stats.skinningPaletteUploads,
        out.stats.skinningPaletteUploadBytes, ctx.frameCount, ctx, out};
    auto& resources = inputs.resources;
    const auto& skinning = inputs.skinning;
    renderer::buffer_state_detail::BufferStateReadScope bufferReads(resources, inputs.renderer);
    auto* gpuDemand = skinning_demand_detail::FindGpuOutputDemand(inputs.legacyContext);

    const bool ownedBatchRequested = renderer::UseOwnedSkinningBatch();
    inputs.statsDemandMode = renderer::GpuSkinningDemandEnabled() ? 1 : 0;
    inputs.requests.clear();
    inputs.matrices.clear();
    const bool packed = renderer::ResolveSkinningBatchShader(inputs.legacyContext.info, resources).IsValid();
    inputs.executed = false;
    const bool skinningProgramReady = resources.Get(skinning.skinningComputeCS) && resources.Get(skinning.skinningCB);
    const bool replayAvailable = packed && skinningProgramReady && inputs.renderer.GetCapabilities().bindless;
    skinning_preparation_detail::PrepareBoneBakeAnimators(inputs, replayAvailable);
    if (!skinningProgramReady) {
        skinning_preparation_detail::InvalidateCollectedRenderers(inputs, trace);
        return;
    }

    skinning_cache_detail::BeginSkinningCacheFrame(resources, inputs.frameCount, trace);
    // EntityID は Scene 内だけで一意。別 Scene の同番号の Animator とパレットを共有しない。
    // 計算済み Renderer は gpuSkinningFrame で再利用するため、既存出力を再 Dispatch しない。
    skinning_cache_detail::ResetSkinningPalettes(resources);
    // 各 submesh の Dispatch は別出力へ書き、相互依存しない。DX12 は UAV バリアを
    // Dispatch ごとに発行せず、このバッチを閉じる時点の 1 回へ集約する。

    skinning_preparation_detail::RendererWorklistLease worklist(inputs.scene);
    const bool rayDemand = RenderExtensionRegistry::Instance().NeedsSceneInputs(ctx);
    skinning_preparation_detail::SkinningPassState pass{inputs, skinCpu, trace, demand, bufferReads, gpuDemand,
        ownedBatchRequested, packed, rayDemand};
    for (EntityID entity : worklist.Entities()) {
        skinning_preparation_detail::RendererStep step(entity, worklist.Storage());
        skinning_preparation_detail::PrepareRenderer(pass, step);
    }

    skinning_preparation_detail::SubmitDemandCapturedTicket(pass);
    skinning_preparation_detail::DispatchSkinningRequests(pass);
    skinning_cache_detail::AccumulateSkinningFrameStats(ctx, out);
    skinning_preparation_detail::ConfirmOwnedBatchPublications(pass);
    skinning_preparation_detail::PublishComputedOutputs(pass);
}

}
