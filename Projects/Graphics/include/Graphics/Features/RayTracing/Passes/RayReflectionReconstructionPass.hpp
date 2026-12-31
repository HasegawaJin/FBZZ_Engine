/// @file    RayReflectionReconstructionPass.hpp
/// @brief   HDR 反射の静止時履歴と限定空間フィルター。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

namespace fbzz::renderer {

/// @note RenderPassWith で書いたパス。Setup が自身のメンバー (反射資源・空間段か) を読むので、Plan を持たず計画は省かない。
class RayReflectionReconstructionPass final : public RenderPassWith<RayReflectionReconstructionPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新。
        const RenderViewLayout& layout; ///< ビューの解像度。
        const RenderPassInputs& passInputs; ///< 描画入力。履歴へ控えるフレーム番号を読む。
    };

    RayReflectionReconstructionPass(RayReflectionViewResources& state, ResourceHandle<ShaderTag> shader, bool spatial)
        : m_state(state), m_shader(shader), m_spatial(spatial) {}
    std::string_view Name() const override { return m_spatial ? passname::RAY_REFLECTION_SPATIAL : passname::RAY_REFLECTION_TEMPORAL; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
private:
    RayReflectionViewResources& m_state;  ///< ビューの反射資源 (非所有)。
    ResourceHandle<ShaderTag> m_shader;  ///< 再構築のシェーダー。
    bool m_spatial;  ///< 空間フィルターを使うか。
};

FBZZ_DECLARE_PASS_WITH(RayReflectionReconstructionPass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
