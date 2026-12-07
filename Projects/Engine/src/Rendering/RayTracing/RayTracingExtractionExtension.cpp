/// @file    RayTracingExtractionExtension.cpp
/// @brief   RayTracing / PathTracing の抽出側の拡張と、Graphics 側の拡張との組の生成。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Engine/Rendering/Extension/RayTracingExtensionSet.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/RayTracing/RayTracingPipeline.hpp>
#include <Graphics/RayTracing/RayTracingRenderExtension.hpp>

namespace fbzz::scene {
namespace {

/// @brief RT・PathTracing の抽出側の拡張。
/// @note 材質・光源・環境・エフェクトの抽出は、通常経路の抽出に残っている (D12b でここへ移す)。
class RayTracingExtractionExtension final : public IRenderExtractionExtension {
public:
    [[nodiscard]] std::string_view Name() const override { return "RayTracing"; }

    [[nodiscard]] bool NeedsSceneInputs(const renderer::RenderPassContext& context) const override
    {
        return renderer::NeedsRaySceneInputs(context);
    }
};

} // namespace

RenderExtensionSet MakeRayTracingExtensionSet()
{
    return RenderExtensionSet{renderer::MakeRayTracingRenderExtension(), std::make_shared<RayTracingExtractionExtension>()};
}

void RegisterRayTracingRenderExtensions()
{
    RenderExtensionRegistry::Instance().Register(MakeRayTracingExtensionSet());
}

} // namespace fbzz::scene
