/// @file    TAAPass.cpp
/// @brief   深度付きの同一履歴世代へ TAA を提出する。
/// @author  Hasegawa Jin
/// @date    2026-06-23

#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Pipeline/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Pipeline/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include "../../Pipeline/View/TaaDepthWitness.hpp"
#include "PostProcessGraphPasses.hpp"
#include <array>
#include <span>

namespace fbzz::renderer {
namespace {

uint32_t TaaHistoryPhase(const RenderPassContext& context)
{
    return static_cast<uint32_t>(context.frameStamp % std::size(context.handles.taaRawHistory));
}

bool SameTaaCamera(const math::Matrix4& previous, const math::Matrix4& current)
{
    for (uint32_t row = 0; row < 4u; ++row) {
        for (uint32_t column = 0; column < 4u; ++column) {
            if (previous.m[row][column] != current.m[row][column]) {
                return false;
            }
        }
    }
    return true;
}

bool PrepareTaaStaticView(RenderPassContext& context, RenderViewResources& view)
{
    if (!view.taa.valid) {
        view.taa.previousDepthInputs.clear();
        view.taa.currentDepthInputs.clear();
    }
    if (!taa_depth_detail::BuildDepthWitness(context, view.taa.currentDepthInputs)) {
        view.taa.previousDepthInputs.clear();
        view.taa.currentDepthInputs.clear();
        return false;
    }
    const bool cameraUnchanged = view.advancedGraphicsSnapshotValid
        && SameTaaCamera(view.advancedGraphicsSnapshot.prevViewProjection, context.camera.GetGpuViewProjection());
    const bool staticView = cameraUnchanged && !view.taa.previousDepthInputs.empty()
        && view.taa.previousDepthInputs == view.taa.currentDepthInputs;
    view.taa.previousDepthInputs.swap(view.taa.currentDepthInputs);
    view.taa.currentDepthInputs.clear();
    return staticView;
}

} // namespace

void TaaPass::Setup(PassBuilder& builder, const RenderPassContext& context) const
{
    // HDR の深度を、速度の無い画素での再投影に使う。
    builder.ReadWrite(resname::LDR).Read(resname::HDR);
    // 履歴の照合 (PrepareTaaProviderHistory) と速度の束縛が読む、前段の結果。
    builder.ReadBlackboardIfWritten(bbkey::VELOCITY_WRITTEN)
           .ReadBlackboardIfWritten(bbkey::SSR_CONTRIBUTION_SUBMITTED)
           .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_DISPATCHED);
    const auto& settings = context.settings;
    if (settings.UsesGBuffer() && !settings.IsUnlit() && !settings.IsWireframe()) {
        builder.Read(resname::GBUFFER);
    }
    if (m_readsVelocity) {
        builder.Read(resname::VELOCITY);
    }
    if (m_phaseHistoryRegistered) {
        const uint32_t writePhase = TaaHistoryPhase(context);
        for (uint32_t phase = 0; phase < std::size(context.handles.taaRawHistory); ++phase) {
            const auto name = TaaRawHistoryName(phase);
            if (phase == writePhase) {
                builder.Write(name);
            } else {
                builder.Read(name);
            }
        }
    }
}

void TaaPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& context) const
{
    const auto& handles = context.handles;
    if (!context.settings.IsTaaActive() || !handles.taaShader.IsValid() || !handles.taaPSO.IsValid()) {
        return;
    }

    // 描画先の構成は資源の記述子と同じ値から明示する。MRT の枚数が target と違うので、ハンドルからは決まらない。
    PipelineRequest request;
    request.shader = handles.taaShader;
    request.pipelineState = handles.taaPSO;

    // 位相履歴が使えないときの描画。履歴の色と深度の 2 枚へ書く。
    request.layout = PipelineTargetLayout::FromDesc(TAA_HISTORY_DESC);
    sink.Add(request);

    // 位相履歴を使う描画 (ExecuteTAAPass の cycleReady)。履歴の 2 枚と位相別の未蓄積色 1 枚の計 3 枚を束縛する。
    // 位相履歴の定数バッファが無いビューでは Execute が使わないので要求しない。
    if (!handles.taaCycleCB.IsValid()) {
        return;
    }
    request.layout = PipelineTargetLayout::ColorOnly(TAA_HISTORY_DESC.format, TAA_HISTORY_DESC.colorCount + TAA_PHASE_DESC.colorCount);
    sink.Add(request);
}

void TaaPass::Execute(PassResources&, RenderPassContext& context)
{
    PrepareTaaProviderHistory(context, m_view);
    const bool staticView = PrepareTaaStaticView(context, m_view);
    m_view.taa.valid = ExecuteTAAPass(context, staticView);
    if (!m_view.taa.valid) {
        m_view.taa.previousDepthInputs.clear();
        m_view.taa.currentDepthInputs.clear();
        return;
    }

    // ExecuteTAAPass が反転したフラグから、今書いた履歴を最新 LDR として公開する。
    auto& handles = context.handles;
    const auto output = handles.taaFlip ? handles.taaHistoryB : handles.taaHistoryA;
    handles.fxaaInput = context.resources.RenderTargets().GetColorTexture(output, 0);
    handles.postProcessInput = handles.fxaaInput;
    context.resourceRegistry.BindTarget(resname::LDR, output);
}

bool ExecuteTAAPass(RenderPassContext& ctx, bool staticView)
{
    auto& r         = ctx.renderer;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;
    if (!ctx.settings.IsTaaActive() ||
        !h.taaShader.IsValid()    || !h.taaPSO.IsValid()    ||
        !h.taaHistoryA.IsValid()  || !h.taaHistoryB.IsValid()) {
        return false;
    }

    // ping-pong: taaFlip=false → A が前フレーム履歴、B に書く。true ならその逆。
    // 同一リソースを SRV/RTV に同時束縛できないため毎フレーム入れ替える。
    auto& historyRead  = h.taaFlip ? h.taaHistoryB : h.taaHistoryA;
    auto& historyWrite = h.taaFlip ? h.taaHistoryA : h.taaHistoryB;

    TaaCycleCB cycle;
    cycle.phaseIndex = TaaHistoryPhase(ctx);
    bool cycleReady = h.taaCycleCB.IsValid();
    for (const auto target : h.taaRawHistory) {
        cycleReady = cycleReady && resources.Get(target) != nullptr;
    }
    if (cycleReady) {
        const std::array<RenderTargetColorAttachment, 3> attachments{{
            {historyWrite, 0u}, {historyWrite, 1u}, {h.taaRawHistory[cycle.phaseIndex], 0u}
        }};
        cycleReady = r.SetRenderTargetColors(attachments, resources);
    }
    if (!cycleReady) {
        r.SetRenderTarget(historyWrite, resources);
    }
    cycle.enabled = cycleReady ? 1u : 0u;
    cycle.reserved[0] = cycleReady && staticView ? 1u : 0u;
    if (h.taaCycleCB.IsValid()) {
        resources.Update(h.taaCycleCB, &cycle, sizeof(cycle));
    }

    // Composite が確定した b5 を保ち、HDR 平均後も同じ色調整・明るさ・フェードを適用する。
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    resources.Update(h.frameCB, &frame, sizeof(frame));

    // t5 は LDR、t8 は確率照明専用の露出済み HDR。画面出力は常に LDR のまま。
    renderer::DrawCall taaDC;
    taaDC.shader          = h.taaShader;
    taaDC.pipelineState   = h.taaPSO;
    // フルスクリーントライアングル
    taaDC.vertexCount     = 3;
    // b0: CameraConstants (inv matrices)
    taaDC.constantBuffers[cb::CAMERA] = h.frameCB;
    taaDC.constantBuffers[cb::TAA_CYCLE] = h.taaCycleCB;
    // b5: Composite と共有する画面寸法と色調整。
    taaDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    // b8: taaFeedback, prevViewProjection
    taaDC.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    taaDC.constantBuffers[cb::CLUSTER] = h.clusterCB;
    // t5: 現フレーム LDR (Composite 出力)
    taaDC.textures[srv::POST_COLOR]        = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LDR), 0);
    const auto* composite = resources.Get(ctx.Res().Target(resname::LDR));
    if (composite && composite->GetColorCount() > 1u) {
        taaDC.textures[srv::TAA_RADIANCE] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LDR), 1);
    }
    if (ctx.settings.lutColorGrading.enabled && h.proceduralColorLut.IsValid()) {
        taaDC.textures[srv::LUT_COLOR_GRADE] = h.proceduralColorLut;
    }
    if (ctx.settings.UsesGBuffer() && !ctx.settings.IsUnlit() && !ctx.settings.IsWireframe()) {
        const auto gbuffer = ctx.Res().Target(resname::GBUFFER);
        if (resources.Get(gbuffer)) {
            taaDC.textures[srv::TAA_SURFACE_MATERIAL] = resources.RenderTargets().GetColorTexture(gbuffer, 0);
            taaDC.textures[srv::TAA_SURFACE_NORMAL] = resources.RenderTargets().GetColorTexture(gbuffer, 1);
            taaDC.textures[srv::TAA_SURFACE_DEPTH] = resources.RenderTargets().GetDepthTexture(gbuffer);
        }
    }
    // t21: TEX_TAA_HISTORY (前フレーム)
    taaDC.textures[srv::TAA_HISTORY]       = resources.RenderTargets().GetColorTexture(historyRead, 0);
    // t6 は同じ履歴世代の対数深度。色だけ過去へ戻して別フレームの深度を使わない。
    taaDC.textures[srv::TAA_HISTORY_DEPTH]        = resources.RenderTargets().GetColorTexture(historyRead, 1);
    // t7: シーン深度。速度を書かない画素 (空・静止物) はこれでカメラの動きだけ再投影する。
    // 束縛しないと無効な添字のディスクリプタを読む。
    taaDC.textures[srv::DEPTH]        = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    // t26: モーションベクター。VelocityPass が動かなかったフレームは無効ハンドルのままで、
    // シェーダー側は B=0 を読んで従来の深度再投影へフォールバックする。
    if (ctx.Res().Blackboard(bbkey::VELOCITY_WRITTEN) && ctx.Res().Target(resname::VELOCITY).IsValid()) {
        taaDC.textures[srv::VELOCITY]   = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::VELOCITY), 0);
    }
    // t9: 粒子の反応マスク。粒子は速度を書かないので、覆われた画素は履歴を信じる割合を下げる。
    if (h.particleReactiveValid && h.particleReactiveRT != nullptr && h.particleReactiveRT->IsValid()) {
        taaDC.textures[srv::TAA_REACTIVE]    = resources.RenderTargets().GetColorTexture(*h.particleReactiveRT, 0);
    }
    if (cycleReady) {
        constexpr std::array<uint32_t, 8> PHASE_SLOTS{
        srv::TAA_PHASE0, srv::TAA_PHASE1, srv::TAA_PHASE2, srv::TAA_PHASE3,
        srv::TAA_PHASE4, srv::TAA_PHASE5, srv::TAA_PHASE6, srv::TAA_PHASE7 };
        for (uint32_t phase = 0; phase < PHASE_SLOTS.size(); ++phase) {
            if (phase != cycle.phaseIndex) {
                taaDC.textures[PHASE_SLOTS[phase]] = resources.RenderTargets().GetColorTexture(h.taaRawHistory[phase], 0u);
            }
        }
    }
    r.Submit(taaDC, resources);

    // フレーム終了後に ping-pong フラグを反転
    h.taaFlip = !h.taaFlip;
    return true;
}

} // namespace fbzz::renderer
