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

/// @brief RayReflectionPass が使う資源と設定の一式。
struct RayReflectionPassInputs {
    RaySceneGpu scene; ///< GPU 側のシーン。
    ResourceHandle<ConstantBufferTag> constants; ///< 定数バッファ。
    ResourceHandle<ShaderTag> shader; ///< 反射のシェーダー。
    bool incomplete = false; ///< シーンが不完全か。
    RayReflectionLightingResources lighting{}; ///< 反射用のライティング資源。
    RayReflectionReconstructionViewResources* reconstruction = nullptr; ///< 再構築資源 (非所有)。使わなければ nullptr。
    ResourceHandle<TextureTag> halfRaw{}; ///< 半解像度の生の反射結果。
};

/// @note 能力・表面・照明の被覆はパイプライン側で検証する。miss と未対応ヒットの alpha は 0。
class RayReflectionPass final : public IRenderPass {
public:
    explicit RayReflectionPass(const RayReflectionPassInputs& inputs)
        : m_scene(inputs.scene), m_constants(inputs.constants), m_shader(inputs.shader), m_incomplete(inputs.incomplete),
          m_lighting(inputs.lighting), m_reconstruction(inputs.reconstruction), m_halfRaw(inputs.halfRaw) {}
    std::string_view Name() const override { return passname::RAY_REFLECTION; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;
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
