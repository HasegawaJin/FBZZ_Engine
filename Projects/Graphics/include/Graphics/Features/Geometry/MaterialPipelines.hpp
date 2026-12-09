/// @file    MaterialPipelines.hpp
/// @brief   材質の PSO 記述の取得。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
namespace fbzz::renderer {
/// @brief 材質の PSO を塗りつぶしで描くか、ワイヤーフレームで描くか。
enum class MaterialFillMode {
    SOLID,     ///< 三角形を塗りつぶして描く。
    WIREFRAME, ///< 三角形の辺だけを線で描く (デバッグ表示)。
};

FBZZ_GRAPHICS_API renderer::ResourceHandle<renderer::PipelineStateTag> GetOrCreateMaterialPSO(
    renderer::ResourceManager& resources,
    renderer::BlendMode        blend,
    bool                       doubleSided,
    int32_t                    depthBias      = 0,
    float                      depthBiasSlope = 0.0f,
    MaterialFillMode           fill = MaterialFillMode::SOLID);
}
