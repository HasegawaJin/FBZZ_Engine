/// @file    GBufferPass.hpp
/// @brief   Deferred の GBuffer と Forward の深度・法線プリパスを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteGBufferPass(const RenderViewInputs& ctx, RenderPassOutputs& out);
enum class GBufferPassMode {
    /// @brief Forward 経路の «深度と法線のプリパス»。画面空間効果への入力だけを作る。
    /// @note Forward に GBuffer は無い。DeferredLighting は動かず、ここで書いた値を読むのは
    /// @note SSAO / GTAO / SSR / 接触影だけ。同じ RT を使うだけで役割が違う。
    /// @see Docs/design/pipeline-boundary.md §4
    DepthNormalPrepass,
    Deferred,       ///< @brief Deferred 本経路。ライティングしないので何も読まない
};
class GBufferPass final : public IRenderPass {
public:
    explicit GBufferPass(GBufferPassMode mode) : m_mode(mode) {}
    FBZZ_GRAPHICS_API std::string_view Name() const override;
    OcclusionDepthRole GetOcclusionDepthRole() const override
    {
        return m_mode == GBufferPassMode::Deferred ? OcclusionDepthRole::MESH_GBUFFER : OcclusionDepthRole::NONE;
    }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;

private:
    GBufferPassMode m_mode;  ///< GBuffer の描画モード
};
}
