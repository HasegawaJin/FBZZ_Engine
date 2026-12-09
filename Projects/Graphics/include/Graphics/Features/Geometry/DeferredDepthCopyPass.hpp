/// @file    DeferredDepthCopyPass.hpp
/// @brief   Deferred の GBuffer の深度を HDR へ写すパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteDeferredDepthCopyPass(const RenderViewInputs& ctx);
class DeferredDepthCopyPass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::DEFERRED_DEPTH_COPY; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::DEFERRED_DEPTH_COPY; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};
}
