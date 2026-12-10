/// @file    AutoExposurePass.cpp
/// @brief   HDR バッファの輝度ヒストグラムから露出を決めて時間順応させる
/// @author  Hasegawa Jin
/// @date    2026-08-25

/// @note ExposureHistogram (輝度ヒストグラム作成) → ExposureAverage (パーセンタイル平均+順応)
/// @note の 2 Dispatch。結果は 1 要素の StructuredBuffer に残ったまま Composite が t29 で読み、
/// @note CPU へ読み戻さない (GPU 完了待ちのストールを避けるため。露出の 1 フレーム遅延は無害)。
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <algorithm>

namespace fbzz::renderer {

namespace {
/// @brief リセット要求の世代。各ビューが `RenderViewResources::exposureResetGeneration` へ写し、食い違う
/// @note フレームで 1 度だけ順応を捨てて合わせる。
/// @note bool でなく世代にするのは、順応の状態がビュー単位 (SceneView/GameView) のため。
/// @note 1 本の bool だと先に走ったビューが消費し、もう片方が古い順応を引きずる。初期値 0 は
/// @note 世代 1 と食い違うので初回フレームは必ずリセットになる。
/// 現在のリセット世代の数。RequestAutoExposureReset が増やす。
uint32_t s_resetGeneration = 1u;
} // namespace

void RequestAutoExposureReset()
{
    // 自動露出の順応状態を破棄するよう要求する。カット切り替えやシーン読み込みの直後など、前の明るさへ引きずられたくないときに呼ぶ。
    // 世代の数を 1 つ増やすだけで、各ビューは次の実行で食い違いに気づいて順応を捨てる。
    ++s_resetGeneration;
}

void AutoExposurePass::Run(PassResources& res, const Inputs& in, RenderPassOutputs&)
{
    // 自動露出 (画面全体の明るさに合わせて明るさの基準を自動調整する、カメラの機能) パスの本体。
    // 画面にどう効くか: 暗い場所から明るい場所へ出たとき、少し遅れて目が慣れるように全体の明るさが自然に調整される。
    // 読むもの: HDR カラー。書くもの: 輝度ヒストグラム (明るさごとの画素数の表) と、露出の結果 (1 要素のバッファ)。Composite が結果を読んで明るさを決める。
    // 呼ばれる時期: HDR の描画が終わったあと、合成 (Composite) より前。
    // 2 回の Compute Shader: (1) ヒストグラムを作る、(2) その平均から目標の露出を求め、現在値を近づける (順応)。
    // 別名。renderer: GPU 命令の記録先、resources: GPU 資源の管理、post: ポストプロセスの資源、view: ビュー専用の露出の状態、ae: 自動露出の設定。
    auto& renderer  = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto& post = in.postProcessResources;
    RenderViewResources& view = in.view;
    const auto& ae  = in.autoExposure;

    // 設定が無効なときの処理。
    if (!ae.enabled) {
        // 無効な間は順応の状態を捨てる。次に有効化したとき、前回の値から
        // ゆっくり動き出すのではなく、その場の明るさへ即座に合う。
        view.exposureResetGeneration = 0u;
        return;
    }
    // 必要なシェーダー、バッファ、HDR の入力のどれかが無ければ何もしない。
    if (!post.exposureHistogramCS.IsValid() || !post.exposureAverageCS.IsValid()
        || !view.exposureHistogram.IsValid() || !view.exposureResult.IsValid()
        || !post.exposureCB.IsValid() || !res.Target(resname::HDR).IsValid()) {
        return;
    }

    // シェーダーへ渡す設定を作る。EV は露出の単位 (1 増えると明るさが 2 倍)。
    // 範囲が逆転したり 0 になったりしてシェーダー内の割り算が壊れないよう、各値を下限・上限で挟んでいる。
    AutoExposureCB data{};
    data.minEV        = ae.minEV;
    // 評価する EV の範囲の幅。最小 0.1 を保証して、割り算で 0 割りにならないようにする。
    data.evRange      = (std::max)(ae.maxEV - ae.minEV, 0.1f);
    // 下側の切り捨て率が上側を追い越すと、採用される帯が消えて露出が固まる。
    data.lowPercent   = std::clamp(ae.lowPercent, 0.0f, 0.99f);
    data.highPercent  = std::clamp(ae.highPercent, data.lowPercent + 0.01f, 1.0f);
    data.speedUp      = (std::max)(ae.speedUp, 0.0f);
    data.speedDown    = (std::max)(ae.speedDown, 0.0f);
    // Play/Stop やエディタのポーズで dt が跳ねると順応が一気に飛ぶ。上限を切る。
    // 目の順応は実時間の現象なので timeScale を掛けない。掛けるとポーズやヒットストップで順応が止まる。
    data.deltaTime    = std::clamp(in.passInputs.unscaledDeltaTime, 0.0f, 0.1f);
    data.compensation = ae.compensation;
    data.minEVClamp   = ae.minExposureEV;
    data.maxEVClamp   = (std::max)(ae.maxExposureEV, ae.minExposureEV);
    // 世代が食い違っていれば 1 を渡し、シェーダーが過去の順応を捨ててその場の明るさへ合わせる。
    data.reset        = (view.exposureResetGeneration != s_resetGeneration) ? 1u : 0u;
    // 設定を定数バッファへ書き込む (CPU から GPU へ値を渡す)。
    resources.Update(post.exposureCB, &data, sizeof(AutoExposureCB));

    // 1. ヒストグラム
    // 1 回目: ヒストグラム。HDR 画像の全画素の輝度を読み、明るさの段階ごとに画素数を数えて exposureHistogram (UAV) に書く。
    // 平均値だけだと一部の極端に明るい点に引きずられるため、分布 (ヒストグラム) から外れ値を除いて平均を取る。
    renderer::ComputeCall histogram;
    histogram.shader             = post.exposureHistogramCS;
    histogram.constantBuffers[cb::MATERIAL] = post.exposureCB;
    // t5: TEX_GBUFFER0
    histogram.srvInputs[srv::POST_COLOR]       = resources.RenderTargets().GetColorTexture(res.Target(resname::HDR), 0);
    // u2
    histogram.uavBuffers[StructuredUavIndex(uav::EXPOSURE_HISTOGRAM)]      = view.exposureHistogram;
    // 画面を 16x16 のタイルで覆うグループ数。(n + 15) / 16 は切り上げ割り算。
    histogram.dispatchX          = (in.layout.width  + 15) / 16;
    histogram.dispatchY          = (in.layout.height + 15) / 16;
    histogram.dispatchZ          = 1;
    // ヒストグラム作成を GPU に実行させる。
    renderer.Dispatch(histogram, resources);

    // 2. 平均と順応
    // 1 グループにするのはビン数 = スレッド数でグループ間の同期が不要なため。
    // 複数グループへ割ると累積和のためにもう 1 パス増える。
    // 2 回目: ヒストグラムから低い側・高い側の割合を除いた平均輝度を求め、現在の露出を目標へ近づけて exposureResult (UAV) に書く。
    renderer::ComputeCall average;
    average.shader             = post.exposureAverageCS;
    average.constantBuffers[cb::MATERIAL] = post.exposureCB;
    // u2
    average.uavBuffers[StructuredUavIndex(uav::EXPOSURE_HISTOGRAM)]      = view.exposureHistogram;
    // u3
    average.uavBuffers[StructuredUavIndex(uav::EXPOSURE_RESULT)]      = view.exposureResult;
    average.dispatchX          = 1;
    average.dispatchY          = 1;
    average.dispatchZ          = 1;
    renderer.Dispatch(average, resources);

    // このビューが最新のリセット世代を受け取ったと記録する。次のフレームからはリセットされない。
    view.exposureResetGeneration = s_resetGeneration;
}


void AutoExposurePass::Setup(PassBuilder& builder, const Plan&) const
{
    // レンダーグラフへの申告: HDR を読む。結果のバッファは Composite が直接参照する。
    builder.Read(resname::HDR);
}

bool AutoExposurePass::IsEnabled(const Plan& plan) const
{
    // 設定で自動露出が有効なときだけ実行する。
    return plan.autoExposure.enabled;
}

FBZZ_DEFINE_PASS_WITH(AutoExposurePass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
