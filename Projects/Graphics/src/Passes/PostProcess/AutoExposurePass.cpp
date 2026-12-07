/// @file    AutoExposurePass.cpp
/// @brief   HDR バッファの輝度ヒストグラムから露出を決めて時間順応させる
/// @author  Hasegawa Jin
/// @date    2026-08-25

/// @note ExposureHistogram (輝度ヒストグラム作成) → ExposureAverage (パーセンタイル平均+順応)
/// @note の 2 Dispatch。結果は 1 要素の StructuredBuffer に残ったまま Composite が t29 で読み、
/// @note CPU へ読み戻さない (GPU 完了待ちのストールを避けるため。露出の 1 フレーム遅延は無害)。
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/ComputeCall.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <algorithm>

namespace fbzz::renderer {

namespace {
/// @brief リセット要求の世代。各ビューが `handles.exposureResetGeneration` へ写し、食い違う
/// @note フレームで 1 度だけ順応を捨てて合わせる。
/// @note bool でなく世代にするのは、順応の状態がビュー単位 (SceneView/GameView) のため。
/// @note 1 本の bool だと先に走ったビューが消費し、もう片方が古い順応を引きずる。初期値 0 は
/// @note 世代 1 と食い違うので初回フレームは必ずリセットになる。
uint32_t s_resetGeneration = 1u;
} // namespace

void RequestAutoExposureReset()
{
    ++s_resetGeneration;
}

void ExecuteAutoExposurePass(RenderPassContext& ctx)
{
    auto& renderer  = ctx.renderer;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;
    const auto& ae  = ctx.settings.autoExposure;

    if (!ae.enabled) {
        // 無効な間は順応の状態を捨てる。次に有効化したとき、前回の値から
        // ゆっくり動き出すのではなく、その場の明るさへ即座に合う。
        h.exposureResetGeneration = 0u;
        return;
    }
    if (!h.exposureHistogramCS.IsValid() || !h.exposureAverageCS.IsValid()
        || !h.exposureHistogram.IsValid() || !h.exposureResult.IsValid()
        || !h.exposureCB.IsValid() || !ctx.Res().Target(resname::HDR).IsValid()) {
        return;
    }

    AutoExposureCB data{};
    data.minEV        = ae.minEV;
    data.evRange      = (std::max)(ae.maxEV - ae.minEV, 0.1f);
    // 下側の切り捨て率が上側を追い越すと、採用される帯が消えて露出が固まる。
    data.lowPercent   = std::clamp(ae.lowPercent, 0.0f, 0.99f);
    data.highPercent  = std::clamp(ae.highPercent, data.lowPercent + 0.01f, 1.0f);
    data.speedUp      = (std::max)(ae.speedUp, 0.0f);
    data.speedDown    = (std::max)(ae.speedDown, 0.0f);
    // Play/Stop やエディタのポーズで dt が跳ねると順応が一気に飛ぶ。上限を切る。
    // 目の順応は実時間の現象なので timeScale を掛けない。掛けるとポーズやヒットストップで順応が止まる。
    data.deltaTime    = std::clamp(ctx.unscaledDeltaTime, 0.0f, 0.1f);
    data.compensation = ae.compensation;
    data.minEVClamp   = ae.minExposureEV;
    data.maxEVClamp   = (std::max)(ae.maxExposureEV, ae.minExposureEV);
    data.reset        = (h.exposureResetGeneration != s_resetGeneration) ? 1u : 0u;
    resources.Update(h.exposureCB, &data, sizeof(AutoExposureCB));

    // 1. ヒストグラム
    renderer::ComputeCall histogram;
    histogram.shader             = h.exposureHistogramCS;
    histogram.constantBuffers[cb::MATERIAL] = h.exposureCB;
    // t5: TEX_GBUFFER0
    histogram.srvInputs[srv::POST_COLOR]       = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0);
    // u2
    histogram.uavBuffers[StructuredUavIndex(uav::EXPOSURE_HISTOGRAM)]      = h.exposureHistogram;
    histogram.dispatchX          = (ctx.width  + 15) / 16;
    histogram.dispatchY          = (ctx.height + 15) / 16;
    histogram.dispatchZ          = 1;
    renderer.Dispatch(histogram, resources);

    // 2. 平均と順応
    // 1 グループにするのはビン数 = スレッド数でグループ間の同期が不要なため。
    // 複数グループへ割ると累積和のためにもう 1 パス増える。
    renderer::ComputeCall average;
    average.shader             = h.exposureAverageCS;
    average.constantBuffers[cb::MATERIAL] = h.exposureCB;
    // u2
    average.uavBuffers[StructuredUavIndex(uav::EXPOSURE_HISTOGRAM)]      = h.exposureHistogram;
    // u3
    average.uavBuffers[StructuredUavIndex(uav::EXPOSURE_RESULT)]      = h.exposureResult;
    average.dispatchX          = 1;
    average.dispatchY          = 1;
    average.dispatchZ          = 1;
    renderer.Dispatch(average, resources);

    h.exposureResetGeneration = s_resetGeneration;
}


void AutoExposurePass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Read(resname::HDR);
}

bool AutoExposurePass::IsEnabled(const RenderPassContext& ctx) const
{
    return ctx.settings.autoExposure.enabled;
}

void AutoExposurePass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteAutoExposurePass(ctx);
}
} // namespace fbzz::renderer
