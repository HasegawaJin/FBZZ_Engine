/// @file    WaterDetailNoise.hpp
/// @brief   全水面が共有するさざ波タイル (WaterDetailNoise) とその取得。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 水面パスごとに 1 ヘッダーへ分け、ファイル名と中身を一致させる。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

namespace fbzz::renderer {
struct WaterDetailNoise {
    renderer::ResourceHandle<renderer::TextureTag> texture;  ///< ディテール法線用のノイズテクスチャ。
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
