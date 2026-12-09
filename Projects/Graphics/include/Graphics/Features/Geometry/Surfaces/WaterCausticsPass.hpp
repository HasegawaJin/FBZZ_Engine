/// @file    WaterCausticsPass.hpp
/// @brief   水面のコースティクスを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {
class WaterCausticsPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "WaterCaustics"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};
}
