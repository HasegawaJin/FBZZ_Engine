/// @file    ViewPipeline.cpp
/// @brief   1 ビューの描画パス全体の組み立ての段取り。各段の中身は ViewPipelineInternal.hpp が並べるファイルにある。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include "ViewPipelineInternal.hpp"
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::renderer {

void BuildViewPipeline(RenderPipeline& pipeline, RenderViewInputs& passCtx,
    RenderViewResources& viewTargets, CommonRenderResources& shared,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions)
{
    // 1 ビューの描画パイプライン (パスの並び) を組み立てる。ビューの描画の中心。
    // 流れ: 組み立てのたびに戻す値の初期化 -> 拡張の準備と描画計画の解決 -> 水と SSR の計画値 -> 資源の申告
    //       -> 不透明 (ジオメトリ・拡張・マスク・不透明の直後のカスタム効果) -> 半透明と水・デカール・パーティクル
    //       -> シーン HDR 段 -> ポストプロセス -> 最後の表示用の段。
    // 呼ばれる時期: ビューを描く前、毎フレーム。
    using namespace view_pipeline_detail;
    const profiler::ProfileScope buildPipelineScope(profiler::ProfilerMarker("RenderSystem::BuildPipeline", "Rendering"));

    // 前フレームのパスの並びを空にし、このフレーム用の準備を始める。
    pipeline.BeginBuild();
    // パスがビューごとの資源 (ビュー専用の描画先・水中媒質の表など) を部品として読めるよう、組み立ての最初に結び付ける。
    passCtx.viewResources = &viewTargets;
    // 繊維を描くパスの IsEnabled が計画から読めるよう、描く繊維があるかをここで 1 回だけ数える (シーン入力は計画から読ませない)。
    passCtx.fibersPresent = passCtx.renderInputs && !passCtx.renderInputs->View().fibers.empty();
    ResetPerBuildPassFlags(passCtx, extensions.renderExtensions);
    // 描画計画が無効なら、何も組み立てずに終了する。
    if (!viewTargets.renderPlan.IsValid()) {
        FBZZ_LOG_ERROR("ViewPipeline: the render plan cannot be executed.");
        return;
    }

    // 拡張の準備と描画計画の解決。拡張がビュー全体を自分で組み立てる方式 (レイトレーシングなど) を引き受けたら、通常の組み立てをここで終える。
    ResetWaterAndTaaState(passCtx, viewTargets);
    PrepareViewPlan(passCtx, viewTargets, shared, extensions.renderExtensions);
    const auto& plan = viewTargets.renderPlan;
    if (!plan.IsValid()) {
        return;
    }
    for (const auto& extension : extensions.renderExtensions) {
        if (extension->BuildWholeView(pipeline, passCtx, viewTargets, shared, extensions)) {
            return;
        }
    }

    // パスを登録する前に、水の媒質と SSR を使う予定かを決める。パスはこの値を読むだけ。
    const auto& opaquePlan = plan.rasterPlan;
    PlanWaterAndScreenSpace(passCtx, viewTargets, opaquePlan);

    // エディターで設定された「このパスは載せない」「これを待つ」と実行順の方針を、今フレームに反映する。
    // 非同期コンピュートを使うかは、設定と描画器の能力 (コンピュートキューがあるか) からここで 1 回だけ決める。パスは UseQueue で望むだけ。
    const auto& rs = passCtx.settings;
    pipeline.SetPassOverrides(rs.graph.passOverrides);
    pipeline.SetSchedulePolicy(rs.graph.schedulePolicy);
    pipeline.SetAsyncComputeQueue(rs.geometry.asyncCompute && passCtx.info.GetCapabilities().asyncComputeQueue);

    // 資源の申告。計画のあとで、AO と接触影の実体を前方描画へ配る。
    const bool upscaleActive = viewTargets.needsUpscale && viewTargets.upscaleSrc.IsValid();
    const bool taaPhaseHistoryRegistered =
        DeclareRasterViewResources(pipeline, passCtx, viewTargets, opaquePlan.HasScreenSpaceInputs(), upscaleActive);
    pipeline.SetAfterPlanHook(&ResolveScreenSpaceTextures);

    // 環境光の反射に使う、BRDF の積分表 (LUT) を作るパス。内容はシーンにも設定にも依存しないので、実際の計算は最初の 1 回だけで、あとは何もしない。
    pipeline.AddPass<IBLBrdfBakePass>();
    if (extensions.begin) {
        extensions.begin();
    }

    // 不透明 -> 半透明 -> シーン HDR の段を、ユーザーの挿入点を挟みながら登録する。
    AddOpaquePasses(pipeline, passCtx, viewTargets, shared, options, extensions);
    AddTransparentPasses(pipeline, opaquePlan);
    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::AfterTransparent);
    }
    AddSceneHdrPasses(pipeline, options.customSceneHdrIndices, extensions);
    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::BeforePostProcess);
    }

    // ポストプロセスと提示の段。アップスケールが必要なら、ポストプロセスの出力は内部解像度の中継先に書き、あとで拡大する。
    const GraphTargetId chainOutput = upscaleActive ? resname::UPSCALE_SRC : resname::OUTPUT;
    AddPostProcessPasses(pipeline, passCtx, viewTargets, options, extensions, {chainOutput, taaPhaseHistoryRegistered});
    AddPresentationPasses(pipeline, passCtx, viewTargets, shared, extensions, chainOutput);
}

} // namespace fbzz::renderer
