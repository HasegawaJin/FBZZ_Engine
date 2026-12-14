/// @file    ViewPipelineInternal.hpp
/// @brief   ビューのパス構成 (資源宣言・組み立て前の計画値・段ごとのパス登録・ポストプロセス) が .cpp 間で共有する、src 内部だけの宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note BuildViewPipeline (ViewPipeline.cpp) が段取りを持ち、各段の中身は次のファイルにある。
/// @note   ViewBuildPlanning.cpp      … 組み立てのたびに戻す値と、パスを登録する前に決める計画値 (水・SSR)
/// @note   ViewResourceDeclarations.cpp … ビューの外の実体 (出力・影・履歴・GBuffer) の申告
/// @note   ViewTransients.cpp         … ビューの中間資源 (一時資源) の申告
/// @note   ViewPassStages.cpp         … 不透明・半透明・シーン HDR・提示の段のパス登録
/// @note   ViewPostProcessPasses.cpp  … ポストプロセスの段のパス登録
#pragma once
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>

#include <array>
#include <string_view>
#include <vector>

namespace fbzz::renderer::view_pipeline_detail {

/// @brief AddPostProcessPasses が、ポストプロセスの連なりの出力先と TAA の履歴の状態を受け取るための束。
struct PostProcessChainTarget {
    GraphTargetId output; ///< ポストプロセスの最終出力 (Output か UpscaleSrc)。
    bool phaseHistoryRegistered = false; ///< TAA の位相履歴の資源を、すでに登録したか。
};

/// @brief 組み立てのたびに戻す計画値 (SSR・外部反射を使う予定か) を初期化し、各拡張へ組み立ての開始を知らせる。
/// @param[in,out] context 当該ビューの描画文脈。
/// @param[in] renderExtensions 登録された拡張の一覧。
void ResetPerBuildPassFlags(RenderViewInputs& context, const RenderExtensionList& renderExtensions);

/// @brief 水の状態を初期化し、TAA が無効なビューでは TAA の履歴と深度の記録も捨てる (古い履歴を次回に使わないため)。
void ResetWaterAndTaaState(RenderViewInputs& context, RenderViewResources& view);

/// @brief 拡張の準備を行い、通常経路の描画計画を解決し、拡張の計画値を決める。
/// @param[in,out] context 当該ビューの描画文脈。
/// @param[in,out] view 当該ビューの資源。解決した計画は view.renderPlan に入る。
/// @param[in,out] shared ビューをまたいで共有する資源。
/// @param[in] renderExtensions 登録された拡張の一覧。
void PrepareViewPlan(RenderViewInputs& context, RenderViewResources& view, CommonRenderResources& shared,
    const RenderExtensionList& renderExtensions);

/// @brief パスを登録する前に、水の媒質と SSR を使う予定かを決めて文脈へ書く。パスはこの値を読むだけ。
/// @param[in,out] context 当該ビューの描画文脈。waterMediumPlanned・waterInterfacePlanned・ssrPassPlanned・ssrQueueComposite を書く。
/// @param[in,out] view 当該ビューの資源。水の媒質の表と、無効にした水域の持ち主を書く。
/// @param[in] opaquePlan 不透明の描画計画。SSR が読む画面空間の入力を作るかを読む。
void PlanWaterAndScreenSpace(RenderViewInputs& context, RenderViewResources& view, const OpaqueRenderPlan& opaquePlan);

/// @brief 計画のあと、AO と接触影の資源を実体のハンドルへ引き当てる。RenderPipeline::SetAfterPlanHook に渡す。
void ResolveScreenSpaceTextures(RenderViewInputs& context);

/// @brief Raster のビューで使う資源のうち、実体をグラフの外が持つもの (出力・影・TAA の履歴・GBuffer・水・遮蔽) を申告し、
/// @brief 中間資源 (DeclareViewTransients) も申告して、グラフの最終出力を設定する。
/// @param[in] screenSpaceReady 画面空間の入力 (深度・法線) が揃っているか。
/// @param[in] upscaleActive 内部解像度から出力の大きさへ拡大するか。
/// @return TAA の位相履歴を申告したか。
bool DeclareRasterViewResources(RenderPipeline& pipeline, const RenderViewInputs& context,
    RenderViewResources& view, bool screenSpaceReady, bool upscaleActive);

/// @brief ジオメトリの準備 (影・クラスター) と不透明物の描画、拡張とユーザーの AfterOpaque、オブジェクトマスク、
/// @brief 不透明の直後のカスタム効果を登録する。
void AddOpaquePasses(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared, const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions);

/// @brief 半透明物と、その後に重ねる効果 (水の合成・デカール・トレイル・霧・パーティクル) のパスを登録する。
void AddTransparentPasses(RenderPipeline& pipeline, const OpaqueRenderPlan& opaquePlan);

/// @brief HDR の最後の段 (選択のマスク・シーン HDR 段のカスタム効果・自動露出・深度の診断表示) のパスを登録する。
void AddSceneHdrPasses(RenderPipeline& pipeline, const std::vector<uint32_t>& customEffects,
    const ViewPipelineExtensions& extensions);

/// @brief 画面に出すための最後の段 (診断表示・アップスケール・UI) を登録する。
/// @param[in] source ポストプロセスの出力先。UPSCALE_SRC なら出力の大きさへ拡大するパスを足す。
void AddPresentationPasses(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared, const ViewPipelineExtensions& extensions, GraphTargetId source);

/// @brief HDR の段のカスタム効果を、並びの順に CustomHdrPass として登録する。
/// @param[in,out] pipeline 登録先のパイプライン。
/// @param[in] prefix パス名の接頭辞 (CustomAfterOpaque・CustomSceneHDR)。後ろに並びの番号が付く。
/// @param[in] indices 設定のカスタム効果の添字の並び。
void AddCustomHdrPasses(RenderPipeline& pipeline, std::string_view prefix, const std::vector<uint32_t>& indices);

/// @brief ポストプロセスの段 (速度・TAA・ブルーム・合成・FXAA・選択の輪郭・カスタム効果) を登録する。
void AddPostProcessPasses(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions,
    const PostProcessChainTarget& chain);

} // namespace fbzz::renderer::view_pipeline_detail
