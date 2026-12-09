/// @file    ForwardTransparentPass.hpp
/// @brief   透明・水面の Forward 描画パス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteDeferredForwardTransparentPass(const RenderViewInputs& ctx, RenderPassOutputs& out);
FBZZ_GRAPHICS_API void ExecuteForwardTransparentPass(const RenderViewInputs& ctx, RenderPassOutputs& out);
class ForwardTransparentPass final : public IRenderPass {
public:
    explicit ForwardTransparentPass(bool deferred = false, bool waterfalls = false)
        : m_deferred(deferred), m_waterfalls(waterfalls) {}
    /// @note Deferred の旧 ID は保存済み passOverrides との互換性のため維持する。
    std::string_view Name() const override
    {
        if (m_waterfalls) {
            return "WaterfallSurfaces";
        }
        return m_deferred ? "DeferredForwardTransparent" : "ForwardTransparent";
    }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;
private:
    bool m_deferred;  ///< ディファード経路の透明パスか
    bool m_waterfalls;  ///< 滝を描くか
};
using DeferredForwardTransparentPass = ForwardTransparentPass;
}
