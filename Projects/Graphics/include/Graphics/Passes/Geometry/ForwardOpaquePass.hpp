/// @file    ForwardOpaquePass.hpp
/// @brief   Forward ビューの不透明メッシュ描画パス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/View/RenderPassNames.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteForwardPasses(RenderPassContext& ctx);
class ForwardOpaquePass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::FORWARD_OPAQUE; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
}
