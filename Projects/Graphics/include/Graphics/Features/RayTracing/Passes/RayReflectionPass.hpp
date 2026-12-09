/// @file    RayReflectionPass.hpp
/// @brief   GBuffer を起点に静的定数 PBR 表面の一段反射を生成する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Features/RayTracing/Reflection/RayReflectionResources.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

namespace fbzz::renderer {

/// @note 能力・表面・照明の被覆はパイプライン側で検証する。miss と未対応ヒットの alpha は 0。
class RayReflectionPass final : public IRenderPass {
public:
    RayReflectionPass(const RaySceneGpu& scene, ResourceHandle<ConstantBufferTag> constants,
        ResourceHandle<ShaderTag> shader, bool incomplete = false, RayReflectionLightingResources lighting = {},
        RayReflectionReconstructionViewResources* reconstruction = nullptr,
        ResourceHandle<TextureTag> halfRaw = {})
        : m_scene(scene), m_constants(constants), m_shader(shader), m_incomplete(incomplete), m_lighting(lighting),
          m_reconstruction(reconstruction), m_halfRaw(halfRaw) {}
    std::string_view Name() const override { return passname::RAY_REFLECTION; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderViewInputs& context, RenderPassOutputs&) override;
private:
    RaySceneGpu m_scene;  ///< GPU 側のシーン。
    ResourceHandle<ConstantBufferTag> m_constants;  ///< 定数バッファ。
    ResourceHandle<ShaderTag> m_shader;  ///< 反射のシェーダー。
    bool m_incomplete = false;  ///< シーンが不完全か。
    RayReflectionLightingResources m_lighting;  ///< 反射用のライティング資源。
    RayReflectionReconstructionViewResources* m_reconstruction = nullptr;  ///< 再構築資源 (非所有)。使わなければ nullptr。
    ResourceHandle<TextureTag> m_halfRaw;  ///< 半解像度の生の反射結果。
};

} // namespace fbzz::renderer
