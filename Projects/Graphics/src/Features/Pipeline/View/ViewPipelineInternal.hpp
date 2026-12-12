/// @file    ViewPipelineInternal.hpp
/// @brief   ビューのパス構成 (資源宣言・カスタム効果・ポストプロセス) が .cpp 間で共有する、src 内部だけの宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>

#include <array>
#include <string_view>
#include <vector>

namespace fbzz::renderer::view_pipeline_detail {

/// @brief AddPostProcessPasses が、ポストプロセスの連なりの出力先と TAA の履歴の状態を受け取るための束。
struct PostProcessChainTarget {
    GraphTargetId output; ///< ポストプロセスの最終出力 (Output か UpscaleSrc)。
    bool phaseHistoryRegistered = false; ///< TAA の位相履歴の資源を、すでに登録したか。
};

/// @brief HDR の段のカスタム効果を、並びの順に CustomHdrPass として登録する。
/// @param[in,out] pipeline 登録先のパイプライン。
/// @param[in] prefix パス名の接頭辞 (CustomAfterOpaque・CustomSceneHDR)。後ろに並びの番号が付く。
/// @param[in] indices 設定のカスタム効果の添字の並び。
void AddCustomHdrPasses(RenderPipeline& pipeline, std::string_view prefix, const std::vector<uint32_t>& indices);

void AddPostProcessPasses(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions,
    const PostProcessChainTarget& chain);

} // namespace fbzz::renderer::view_pipeline_detail
