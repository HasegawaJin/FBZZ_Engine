/// @file    RayPathTracePass.hpp
/// @brief   Reference Path の光輸送と Progressive HDR 蓄積を記録する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Features/RayTracing/PathTracing/RayPathTraceResources.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

namespace fbzz::renderer {

/// @pre state はパイプライン実行終了まで移動・破棄しない。Prepare が履歴 key と reset flag を確定済み。
class RayPathTracePass final : public IRenderPass {
public:
    RayPathTracePass(RayPathViewResources& state, ResourceHandle<ShaderTag> shader)
        : m_state(state), m_shader(shader) {}
    std::string_view Name() const override { return passname::RAY_PATH_TRACE; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;
private:
    RayPathViewResources& m_state;  ///< ビューのパストレース資源 (非所有)。
    ResourceHandle<ShaderTag> m_shader;  ///< パストレースのシェーダー。
};

} // namespace fbzz::renderer
