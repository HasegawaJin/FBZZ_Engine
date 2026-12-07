/// @file    ParticleReactivePass.hpp
/// @brief   パーティクルが TAA へ与える影響のマスクを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteParticleReactivePass(RenderPassContext& ctx);
class ParticleReactivePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "ParticleReactive"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API bool IsEnabled(const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
}
