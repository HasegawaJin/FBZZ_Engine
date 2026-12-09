/// @file    RayGameReconstructionPass.hpp
/// @brief   Game 輸送成分の境界検証付き時間・空間再構成。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Features/RayTracing/PathTracing/RayPathTraceResources.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

namespace fbzz::renderer {

/// @note 空間処理後の表示を RAW/reference 履歴へ書き戻さない。履歴表は SRV/UAV を別実体にする。
class RayGameReconstructionPass final : public IRenderPass {
public:
    RayGameReconstructionPass(RayPathViewResources& state, ResourceHandle<ShaderTag> shader, bool spatial)
        : m_state(state), m_shader(shader), m_spatial(spatial) {}
    std::string_view Name() const override { return m_spatial ? passname::RAY_GAME_SPATIAL : passname::RAY_GAME_TEMPORAL; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& context) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override;
private:
    RayPathViewResources& m_state;  ///< ビューのパストレース資源 (非所有)。
    ResourceHandle<ShaderTag> m_shader;  ///< 再構築のシェーダー。
    bool m_spatial = false;  ///< 空間フィルターを使うか。
};

} // namespace fbzz::renderer
