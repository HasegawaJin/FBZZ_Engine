/// @file    ForwardOpaquePass.hpp
/// @brief   Forward ビューの不透明メッシュ描画パス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteForwardPasses(const RenderViewInputs& ctx, RenderPassOutputs& out);
class ForwardOpaquePass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::FORWARD_OPAQUE; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};
}
