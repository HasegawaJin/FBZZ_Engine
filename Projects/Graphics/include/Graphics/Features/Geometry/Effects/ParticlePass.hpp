/// @file    ParticlePass.hpp
/// @brief   パーティクルの描画パス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
namespace fbzz::renderer {
/// @note パーティクル最大描画数。RenderSystem の VB/IB 確保と ParticlePass で共有する。
constexpr int kMaxParticleDraw = 10000;
FBZZ_GRAPHICS_API void ExecuteParticlePass(const RenderViewInputs& context, RenderPassOutputs& out);
class ParticlePass final : public IRenderPass {
public:
    std::string_view Name() const override { return "Particle"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};
}
