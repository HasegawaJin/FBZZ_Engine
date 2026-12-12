/// @file    TAAPass.cpp
/// @brief   深度付きの同一履歴世代へ TAA を提出する。
/// @author  Hasegawa Jin
/// @date    2026-06-23

#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include "../Pipeline/View/TaaDepthWitness.hpp"
#include "PostProcessGraphPasses.hpp"
#include <array>
#include <span>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>

namespace fbzz::renderer {

FBZZ_DEFINE_PASS_WITH(TaaPass, FBZZ_GRAPHICS_API);

namespace {

uint32_t TaaHistoryPhase(uint64_t frameStamp)
{
    // 履歴の「位相」(何フレームで 1 周する履歴のうち、今フレームが何番目か) を返す。
    // 位相は frameStamp (フレーム通し番号) を履歴の枚数で割った余りで決まり、毎フレーム 0, 1, 2, ... と巡る。
    return static_cast<uint32_t>(frameStamp % TaaCycleCB::PHASE_COUNT);
}

bool SameTaaCamera(const math::Matrix4& previous, const math::Matrix4& current)
{
    // 前フレームと今フレームのカメラ行列が完全に同じか (カメラが静止しているか) を調べる。
    // 浮動小数の値をそのまま比べるので、少しでも動けば false になる。
    for (uint32_t row = 0; row < 4u; ++row) {
        for (uint32_t column = 0; column < 4u; ++column) {
            if (previous.m[row][column] != current.m[row][column]) {
                return false;
            }
        }
    }
    return true;
}

/// @brief TAA が表面の違い (GBuffer の材質・法線・深度) を読むか。申告 (Setup) と束縛 (BindOptionalTaaInputs) が同じ判定を使う。
/// @param[in] in TAA の入力。
/// @return GBuffer を使う描画方式で、Unlit でもワイヤーフレームでもないとき true。
bool UsesSurfaceGBuffer(const TaaPass::Inputs& in)
{
    return in.plan.UsesGBuffer() && !in.plan.IsUnlit() && !in.plan.IsWireframe();
}

bool PrepareTaaStaticView(const TaaPass::Inputs& in)
{
    auto& view = in.view;
    // 「画面が静止しているか」を判定し、深度の記録 (前フレームと今フレームの深度の目印) を更新する。
    // 静止していると判断できれば、TAA は履歴をより強く信用して、ちらつきを抑えた滑らかな絵にできる。
    // 手順: 深度の目印を作り、カメラ行列と深度の目印が前フレームと一致するかを確かめる。
    // 前フレームの TAA が無効だった場合、古い深度の記録は信用できないので捨てる。
    if (!view.taa.valid) {
        view.taa.previousDepthInputs.clear();
        view.taa.currentDepthInputs.clear();
    }
    // 今フレームの深度の目印 (witness) を作る。作れなければ静止とは言えないので、記録を捨てて false を返す。
    if (!taa_depth_detail::BuildDepthWitness({in.core, in.passInputs, in.layout, in.culling, in.plan, in.geometry}, view.taa.currentDepthInputs)) {
        view.taa.previousDepthInputs.clear();
        view.taa.currentDepthInputs.clear();
        return false;
    }
    // カメラが動いておらず、深度の目印も前フレームと同じなら「静止」と判定する。
    const bool cameraUnchanged = view.advancedGraphicsSnapshotValid
        && SameTaaCamera(view.advancedGraphicsSnapshot.prevViewProjection, in.core.GetCamera().GetGpuViewProjection());
    const bool staticView = cameraUnchanged && !view.taa.previousDepthInputs.empty()
        && view.taa.previousDepthInputs == view.taa.currentDepthInputs;
    // 今回の目印を「前フレーム分」として保存し、次のフレームの比較に使う。
    view.taa.previousDepthInputs.swap(view.taa.currentDepthInputs);
    view.taa.currentDepthInputs.clear();
    return staticView;
}

/// @brief TAA の描画コールへ、状況によって使える入力 (合成の 2 枚目の色・LUT・GBuffer・速度・粒子の反応マスク) を結び付ける。
void BindOptionalTaaInputs(const TaaPass::Inputs& in, renderer::DrawCall& taaDC)
{
    auto& resources = in.core.Resources();
    const auto res = in.core.Res();
    const auto* composite = resources.Get(res.Target(resname::LDR));
    // 合成の出力に 2 枚目の色があれば、それも読み取り用に結び付ける。
    if (composite && composite->GetColorCount() > 1u) {
        taaDC.textures[srv::TAA_RADIANCE] = resources.RenderTargets().GetColorTexture(res.Target(resname::LDR), 1);
    }
    // LUT (色の対応表) による色調整が有効なら結び付ける (履歴を混ぜたあとも同じ色調整を適用するため)。
    const auto lut = in.postProcessResources.proceduralColorLut;
    if (in.lutColorGrading.enabled && lut.IsValid()) {
        taaDC.textures[srv::LUT_COLOR_GRADE] = lut;
    }
    // GBuffer を使う描画方式なら、材質・法線・深度を結び付ける。TAA が表面の違いを見分けて、履歴を混ぜるか判断するために使う。
    if (UsesSurfaceGBuffer(in)) {
        const auto gbuffer = res.Target(resname::GBUFFER);
        if (resources.Get(gbuffer)) {
            taaDC.textures[srv::TAA_SURFACE_MATERIAL] = resources.RenderTargets().GetColorTexture(gbuffer, 0);
            taaDC.textures[srv::TAA_SURFACE_NORMAL] = resources.RenderTargets().GetColorTexture(gbuffer, 1);
            taaDC.textures[srv::TAA_SURFACE_DEPTH] = resources.RenderTargets().GetDepthTexture(gbuffer);
        }
    }
    // t26: モーションベクター。VelocityPass が動かなかったフレームは無効ハンドルのままで、
    // シェーダー側は B=0 を読んで従来の深度再投影へフォールバックする。
    if (res.Blackboard(bbkey::VELOCITY_WRITTEN) && res.Target(resname::VELOCITY).IsValid()) {
        taaDC.textures[srv::VELOCITY]   = resources.RenderTargets().GetColorTexture(res.Target(resname::VELOCITY), 0);
    }
    // t9: 粒子の反応マスク。粒子は速度を書かないので、覆われた画素は履歴を信じる割合を下げる。
    if (res.Blackboard(bbkey::PARTICLE_REACTIVE_VALID) && in.view.particleReactiveRT.IsValid()) {
        taaDC.textures[srv::TAA_REACTIVE]    = resources.RenderTargets().GetColorTexture(in.view.particleReactiveRT, 0);
    }
}

} // namespace

namespace {

/// @brief TAA を 1 回記録する。履歴の色・深度を読み、今フレームの色と混ぜて履歴へ書く。
/// @param[in] in TAA の入力。
/// @param[in] staticView 前回と同じ非ジッター射影・幾何・被覆がホスト側で証明できる場合だけ true。
/// @return 色・深度の同じ履歴世代へ描画を提出したら true。必須資源が無ければ false。
bool RecordTaa(const TaaPass::Inputs& in, bool staticView)
{
    // TAA (Temporal Anti-Aliasing。時間方向のアンチエイリアス) パスの本体。
    // 画面にどう効くか: 毎フレームカメラをわずかにずらして描き (ジッター)、過去の絵と混ぜ合わせることで、輪郭のギザギザやちらつきを抑える。
    // 読むもの: 現フレームの LDR、前フレームの履歴 (色と深度)、速度 (モーションベクター)、深度、GBuffer、粒子の反応マスク。
    // 書くもの: 今フレームの履歴 (色と深度の 2 枚)。位相履歴が使える場合は、位相ごとの未蓄積の色も 1 枚書く。
    // 呼ばれる時期: ポストプロセスの合成 (Composite) の後。成功したら true。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、post: ポストプロセスの資源、taa: ビューが持つ TAA の履歴。
    auto& r         = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto& post = in.postProcessResources;
    auto& view      = in.view;
    auto& taa       = view.taa;
    // TAA が無効、またはシェーダー・PSO・履歴が無いときは何もしない (false)。
    if (!in.screenSpace.taaActive ||
        !post.taaShader.IsValid()    || !post.taaPSO.IsValid()    ||
        !taa.ColorA().IsValid()  || !taa.ColorB().IsValid()) {
        return false;
    }

    // ping-pong: taaFlip=false → A が前フレーム履歴、B に書く。true ならその逆。
    // 同一リソースを SRV/RTV に同時束縛できないため毎フレーム入れ替える。
    // 履歴は 2 枚 (A, B) を交互に使うピンポン方式。1 つの資源を読み取りと書き込みに同時には使えないため、前フレームのものを読み、もう片方へ書く。
    const auto historyRead  = taa.ReadTarget();
    const auto historyWrite = taa.WriteTarget();
    const auto cycleCB = taa.CycleCB();

    // 位相履歴 (数フレームぶんの未蓄積の色を位相別に持つ仕組み) のための定数を準備する。
    TaaCycleCB cycle;
    cycle.phaseIndex = TaaHistoryPhase(in.passInputs.frameStamp);
    // 位相履歴を使えるか。定数バッファと、すべての位相の履歴テクスチャが生きていれば使える。
    bool cycleReady = cycleCB.IsValid();
    for (uint32_t phase = 0; phase < TaaCycleCB::PHASE_COUNT; ++phase) {
        cycleReady = cycleReady && resources.Get(taa.PhaseHistory(phase)) != nullptr;
    }
    // 描画先を 3 枚 (履歴の色・履歴の深度・今位相の色) にまとめて設定する。設定できなければ位相履歴は使わない。
    if (cycleReady) {
        const std::array<RenderTargetColorAttachment, 3> attachments{{
            {historyWrite, 0u}, {historyWrite, 1u}, {taa.PhaseHistory(cycle.phaseIndex), 0u}
        }};
        cycleReady = r.SetRenderTargetColors(attachments, resources);
    }
    // 位相履歴が使えないときは、履歴の色と深度の 2 枚だけを描画先にする。
    if (!cycleReady) {
        r.SetRenderTarget(historyWrite, resources);
    }
    // 位相履歴の有効フラグと、画面が静止しているかのフラグをシェーダーへ渡す。
    cycle.enabled = cycleReady ? 1u : 0u;
    cycle.reserved[0] = cycleReady && staticView ? 1u : 0u;
    if (cycleCB.IsValid()) {
        resources.Update(cycleCB, &cycle, sizeof(cycle));
    }

    // Composite が確定した b5 を保ち、HDR 平均後も同じ色調整・明るさ・フェードを適用する。
    // カメラの定数を、ジッター (カメラを小さくずらす量。NDC = 正規化された画面座標) 込みで作って書き込む。
    const auto frame = MakeCameraFrameCB(in.core.GetCamera(), in.layout.taaJitterNdcX, in.layout.taaJitterNdcY);
    const auto frameCB = in.common.frameCB;
    resources.Update(frameCB, &frame, sizeof(frame));

    // t5 は LDR、t8 は確率照明専用の露出済み HDR。画面出力は常に LDR のまま。
    // 全画面三角形 (頂点 3 つ) を描き、ピクセルシェーダーが現フレームと履歴を混ぜる。
    renderer::DrawCall taaDC;
    taaDC.shader          = post.taaShader;
    taaDC.pipelineState   = post.taaPSO;
    // フルスクリーントライアングル
    taaDC.vertexCount     = 3;
    // b0: CameraConstants (inv matrices)
    taaDC.constantBuffers[cb::CAMERA] = frameCB;
    taaDC.constantBuffers[cb::TAA_CYCLE] = cycleCB;
    // b5: Composite と共有する画面寸法と色調整。
    taaDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    // b8: taaFeedback, prevViewProjection
    taaDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    taaDC.constantBuffers[cb::CLUSTER] = in.clusterLightResources.clusterCB;
    // t5: 現フレーム LDR (Composite 出力)
    taaDC.textures[srv::POST_COLOR]        = resources.RenderTargets().GetColorTexture(in.core.Res().Target(resname::LDR), 0);
    // 合成の出力の 2 枚目・LUT・GBuffer・速度・粒子の反応マスクのうち、使えるものを結び付ける。
    BindOptionalTaaInputs(in, taaDC);
    // t21: TEX_TAA_HISTORY (前フレーム)
    taaDC.textures[srv::TAA_HISTORY]       = resources.RenderTargets().GetColorTexture(historyRead, 0);
    // t6 は同じ履歴世代の対数深度。色だけ過去へ戻して別フレームの深度を使わない。
    taaDC.textures[srv::TAA_HISTORY_DEPTH]        = resources.RenderTargets().GetColorTexture(historyRead, 1);
    // t7: シーン深度。速度を書かない画素 (空・静止物) はこれでカメラの動きだけ再投影する。
    // 束縛しないと無効な添字のディスクリプタを読む。
    taaDC.textures[srv::DEPTH]        = resources.RenderTargets().GetDepthTexture(in.core.Res().Target(resname::HDR));
    if (cycleReady) {
        // 位相履歴を使うときは、今フレームが書く位相以外のテクスチャをすべて読み取り用に結び付ける。
        constexpr std::array<uint32_t, 8> PHASE_SLOTS{
        srv::TAA_PHASE0, srv::TAA_PHASE1, srv::TAA_PHASE2, srv::TAA_PHASE3,
        srv::TAA_PHASE4, srv::TAA_PHASE5, srv::TAA_PHASE6, srv::TAA_PHASE7 };
        for (uint32_t phase = 0; phase < PHASE_SLOTS.size(); ++phase) {
            if (phase != cycle.phaseIndex) {
                taaDC.textures[PHASE_SLOTS[phase]] = resources.RenderTargets().GetColorTexture(taa.PhaseHistory(phase), 0u);
            }
        }
    }
    // TAA の描画を GPU に送る。
    r.Submit(taaDC, resources);

    // フレーム終了後に ping-pong フラグを反転
    taa.flip = !taa.flip;
    return true;
}

} // namespace

void TaaPass::Setup(PassBuilder& builder, const Inputs& in) const
{
    // レンダーグラフ (パスの読み書きから実行順を決める仕組み) への申告。
    // 読み書き: LDR (合成後の画像。履歴との混合結果で上書きする)。読む: HDR の深度、ブラックボード (他パスの結果の合図)、GBuffer、速度、位相履歴。
    // HDR の深度を、速度の無い画素での再投影に使う。
    builder.ReadWrite(resname::LDR).Read(resname::HDR, PassBuilder::Purpose::DEPTH_READ);
    // 履歴の照合 (PrepareTaaProviderHistory) と速度の束縛が読む、前段の結果。
    builder.ReadBlackboardIfWritten(bbkey::VELOCITY_WRITTEN)
           .ReadBlackboardIfWritten(bbkey::SSR_CONTRIBUTION_SUBMITTED)
           .ReadBlackboardIfWritten(bbkey::EXTERNAL_REFLECTION_OUTCOME)
           .ReadBlackboardIfWritten(bbkey::PARTICLE_REACTIVE_VALID);
    // 公開した結果 (FXAA の入力) は、LDR の鎖と同じ登録順に書く。
    builder.WriteBlackboard(bbkey::FXAA_INPUT).WriteBlackboard(bbkey::POST_PROCESS_INPUT);
    if (UsesSurfaceGBuffer(in)) {
        builder.Read(resname::GBUFFER);
    }
    if (m_readsVelocity) {
        builder.Read(resname::VELOCITY, PassBuilder::Purpose::COLOR_READ);
    }
    // 位相ごとの履歴テクスチャのうち、今フレームが書く 1 枚は「書く」、残りは「読む」と申告する。
    if (m_phaseHistoryRegistered) {
        const uint32_t writePhase = TaaHistoryPhase(in.passInputs.frameStamp);
        for (uint32_t phase = 0; phase < TaaCycleCB::PHASE_COUNT; ++phase) {
            const auto history = resname::TAA_PHASE_HISTORIES.At(phase);
            if (phase == writePhase) {
                builder.Write(history);
            } else {
                builder.Read(history);
            }
        }
    }
}

void TaaPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。履歴を準備し、画面の静止判定をして TAA を実行し、成功したら結果を最新の LDR として公開する。
    auto& view = in.view;
    PrepareTaaProviderHistory(resources, in.core.Resources(), in.screenSpace, in.passInputs.frameStamp, in.taa, view);
    const bool staticView = PrepareTaaStaticView(in);
    view.taa.valid = RecordTaa(in, staticView);
    if (!view.taa.valid) {
        view.taa.previousDepthInputs.clear();
        view.taa.currentDepthInputs.clear();
        return;
    }

    // RecordTaa が反転したフラグから、今書いた履歴を最新の結果として公開する (反転後の読み側が、今書いた履歴)。
    const auto output = view.taa.ReadTarget();
    // 次のパス (FXAA など) が読む入力として、今書いた履歴テクスチャを登録する。
    const auto latest = in.core.Resources().RenderTargets().GetColorTexture(output, 0);
    resources.Blackboard(bbkey::FXAA_INPUT) = latest;
    resources.Blackboard(bbkey::POST_PROCESS_INPUT) = latest;
}

} // namespace fbzz::renderer
