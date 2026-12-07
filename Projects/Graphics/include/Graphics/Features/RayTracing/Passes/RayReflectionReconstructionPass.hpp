/// @file    RayReflectionReconstructionPass.hpp
/// @brief   HDR 反射の静止時履歴と限定空間フィルター。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionResources.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

namespace fbzz::renderer {
class RayReflectionReconstructionPass final : public IRenderPass {
public:
    RayReflectionReconstructionPass(RayReflectionViewResources& state, ResourceHandle<ShaderTag> shader, bool spatial)
        : m_state(state), m_shader(shader), m_spatial(spatial) {}
    std::string_view Name() const override { return m_spatial ? passname::RAY_REFLECTION_SPATIAL : passname::RAY_REFLECTION_TEMPORAL; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& context) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& context) override;
private:
    RayReflectionViewResources& m_state;
    ResourceHandle<ShaderTag> m_shader;
    bool m_spatial;
};
} // namespace fbzz::renderer
