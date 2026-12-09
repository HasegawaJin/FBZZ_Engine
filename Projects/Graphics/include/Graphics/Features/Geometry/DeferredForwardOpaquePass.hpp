/// @file    DeferredForwardOpaquePass.hpp
/// @brief   Deferred ビューの不透明 Forward 描画を HDR に合成するパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
namespace fbzz::renderer {
/// @brief Forward に振り分けられた不透明メッシュを既存の HDR に描く。
/// @param[in,out] ctx Deferred ビューの描画資源とコマンドの状態。
FBZZ_GRAPHICS_API void ExecuteDeferredForwardOpaquePass(const RenderViewInputs& ctx, RenderPassOutputs& out);

/// @brief Deferred ビューの不透明 Forward 描画を HDR に合成する。
class DeferredForwardOpaquePass final : public IRenderPass {
public:
    std::string_view Name() const override { return passname::DEFERRED_FORWARD_OPAQUE; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
};
}
