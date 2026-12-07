/// @file    WaterMediumResources.hpp
/// @brief   水中アトラスと水面境界のシェーダー資源の準備 (PrepareWaterMediumResources) と準備完了の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 以前は WaterRenderPass.hpp にまとめて宣言していた。名前と中身を合わせるために分けた。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>

namespace fbzz::renderer {
struct RenderViewResources;

/// @brief ビューのグラフが描画先を宣言する前に、水中アトラスと水面境界のシェーダー資源を用意する。
[[nodiscard]] FBZZ_GRAPHICS_API bool WaterMediumPipelineResourcesReady(renderer::ResourceManager& resources);

/// @pre ビューごとにグラフを作る際、描画先の宣言前に 1 回呼ぶ。
/// @return 現在のビューに水中描画の有効な入力と資源が揃っていれば true。
FBZZ_GRAPHICS_API bool PrepareWaterMediumResources(RenderPassContext& ctx, RenderViewResources& viewTargets);

} // namespace fbzz::renderer
