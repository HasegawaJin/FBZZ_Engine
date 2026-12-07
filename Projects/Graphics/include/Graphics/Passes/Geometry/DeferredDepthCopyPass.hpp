/// @file    DeferredDepthCopyPass.hpp
/// @brief   Deferred の GBuffer の深度を HDR へ写すパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/View/RenderPassNames.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteDeferredDepthCopyPass(RenderPassContext& ctx);
class DeferredDepthCopyPass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::DEFERRED_DEPTH_COPY; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::DEFERRED_DEPTH_COPY; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
}
