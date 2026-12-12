/// @file    WaterMediumResources.hpp
/// @brief   水中アトラスと水面境界のシェーダー資源の準備 (PrepareWaterMediumResources) と準備完了の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 水面パスごとに 1 ヘッダーへ分け、ファイル名と中身を一致させる。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>

namespace fbzz::renderer {
struct RenderViewResources;

/// @brief ビューのグラフが描画先を宣言する前に、水中アトラスと水面境界のシェーダー資源を用意する。
[[nodiscard]] FBZZ_GRAPHICS_API bool WaterMediumPipelineResourcesReady(renderer::ResourceManager& resources);

/// @brief このビューで使う水域を選び、水中の媒質の表・アトラス・水面境界の描画先を用意して、水の計画を書く。
/// @pre ビューごとにグラフを作る際、描画先の宣言前に 1 回呼ぶ。
/// @param[in] core このビューの共通部分 (資源・カメラ・描画を許すレイヤー・解像度・シーン入力の水域を読む)。
/// @param[in] culling 視錐台で絞るかどうかと、判定ビューの錐台 (組み立てていない入力では描くカメラから作る)。
/// @param[out] water 準備の結果 (媒質・界面を使う見込み・乾いたタイル・品質を抑えたか)。最初に空へ戻してから書く。
/// @param[in,out] viewTargets このビューの媒質の表・アトラス・境界の描画先と、無効にした水域の記録。
/// @return 現在のビューに水中描画の有効な入力と資源が揃っていれば true。
FBZZ_GRAPHICS_API bool PrepareWaterMediumResources(const ViewCore& core, const RenderCullingState& culling, RenderWaterState& water,
    RenderViewResources& viewTargets);

} // namespace fbzz::renderer
