/// @file    WaterDetailNoise.hpp
/// @brief   全水面が共有するさざ波タイル (WaterDetailNoise) とその取得。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 以前は WaterRenderPass.hpp にまとめて宣言していた。名前と中身を合わせるために分けた。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

namespace fbzz::renderer {
struct WaterDetailNoise {
    renderer::ResourceHandle<renderer::TextureTag> texture;
    /// @note RG を [-1,1] へ戻したあとに掛ける係数。Water.hlsl の g_normalParams.z へ渡す。
    float derivativeScale = 1.0f;
    /// @note 1 / タイル 1 辺のノイズセル数。Water.hlsl の g_timeParams.z へ渡す。
    float invTileCells = 1.0f;
};

/// @note 全水面が共有するさざ波タイルを返す (初回に焼く)。
/// @note マテリアルプレビューも同じタイルを引く。別々に焼くとプレビューと本編で
/// @note さざ波の位相が食い違い、詰めた値がビューポートで再現しない。
/// @see Docs/design/water-waves.md
[[nodiscard]] FBZZ_GRAPHICS_API const WaterDetailNoise& GetWaterDetailNoise(renderer::ResourceManager& resources);

} // namespace fbzz::renderer
