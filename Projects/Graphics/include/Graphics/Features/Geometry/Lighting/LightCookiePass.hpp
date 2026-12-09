/// @file    LightCookiePass.hpp
/// @brief   ライト Cookie をアトラスへ焼くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteLightCookiePass(const RenderViewInputs& ctx);
FBZZ_GRAPHICS_API void ReleaseLightCookieCache();
class LightCookiePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "LightCookie"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};
}
