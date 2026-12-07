/// @file    ClusterLightCullPass.hpp
/// @brief   クラスターライトの振り分けパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void ExecuteClusterLightCullPass(RenderPassContext& ctx);
class ClusterLightCullPass final : public IRenderPass {
public:
    std::string_view Name() const override { return "ClusterLightCull"; }
    void Setup(PassBuilder&, const RenderPassContext&) const override {}
    bool AllowCulling() const override { return false; }
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;
};
}
