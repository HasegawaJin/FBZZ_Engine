/// @file    DeferredLightingPass.hpp
/// @brief   Deferred のライティングパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteDeferredLightingPass(RenderPassContext& ctx);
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
