/// @file    RayTracingViewExtensions.hpp
/// @brief   RT を有効にしたビュー構築のテストが、RayTracing の拡張を登録した ViewPipelineExtensions を得る補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 拡張を登録しないビュー構築では RT のパスが一切入らない。RT のテストだけがここから拡張を借りる。
#pragma once
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Features/RayTracing/RayTracingRenderExtension.hpp>
#include <array>
#include <memory>

namespace fbzz::tests {

/// @return RayTracing の拡張 1 つだけの一覧。プロセスで共有し、テストの間は生き続ける。
[[nodiscard]] inline renderer::RenderExtensionList RayTracingRenderExtensions()
{
    static const std::array<std::shared_ptr<renderer::IRenderExtension>, 1> EXTENSIONS{renderer::MakeRayTracingRenderExtension()};
    return EXTENSIONS;
}

/// @param[in] extensions ホストのフック。省略時は何も持たない。
/// @return extensions に RayTracing の拡張の一覧を足したもの。
[[nodiscard]] inline renderer::ViewPipelineExtensions WithRayTracing(renderer::ViewPipelineExtensions extensions = {})
{
    extensions.renderExtensions = RayTracingRenderExtensions();
    return extensions;
}

} // namespace fbzz::tests
