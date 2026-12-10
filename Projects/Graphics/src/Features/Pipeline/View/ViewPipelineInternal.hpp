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

/// @brief カスタムポストプロセスが交互に使う中間ターゲットの資源名。
inline constexpr std::array<std::string_view, 2> CUSTOM_POST_TARGETS{"CustomPostProcess0", "CustomPostProcess1"};

/// @brief AddPostProcessPasses が、ポストプロセスの連なりの出力先と TAA の履歴の状態を受け取るための束。
struct PostProcessChainTarget {
    std::string_view output; ///< ポストプロセスの最終出力の資源名。
    bool phaseHistoryRegistered = false; ///< TAA の位相履歴の資源を、すでに登録したか。
};

void AddCustomHdrPasses(RenderPipeline& pipeline, const RenderViewInputs& context, std::string_view prefix,
    const std::vector<uint32_t>& indices);

void AddPostProcessPasses(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions,
    const PostProcessChainTarget& chain);

} // namespace fbzz::renderer::view_pipeline_detail
