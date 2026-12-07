/// @file    DeferredLightingPass.hpp
/// @brief   Deferred のライティングパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
/// @brief Deferred ライティングを記録する。
/// @param[in,out] ctx 当該ビューの文脈。Execute の結果はブラックボード (ctx.Res()) へ書く。
/// @param[in] reflectionSource true のとき、SSR に渡す反射合成前の照明入力 (反射ソース) として描く。
FBZZ_GRAPHICS_API void ExecuteDeferredLightingPass(RenderPassContext& ctx, bool reflectionSource = false);
class DeferredLightingPass final : public IRenderPass {
public:
    explicit DeferredLightingPass(bool reflectionSource = false) : m_reflectionSource(reflectionSource) {}
    std::string_view Name() const override
    {
        return m_reflectionSource ? "ReflectionSourceLighting" : "DeferredLighting";
    }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;

private:
    bool m_reflectionSource;  ///< 反射ソース用にライティングするか
};
}
