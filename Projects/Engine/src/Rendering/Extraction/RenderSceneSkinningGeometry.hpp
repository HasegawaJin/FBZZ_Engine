/// @file    RenderSceneSkinningGeometry.hpp
/// @brief   スキン姿勢の抽出に使う内部境界。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include "RenderSceneExtraction.hpp"

namespace fbzz::asset { struct Model; }

namespace fbzz::scene {
struct SkinnedMeshRenderer;

namespace render_extraction_detail {

/// @brief 現在の姿勢、モデルのバインド姿勢、単位行列の順に骨パレットを解決する。
/// @param[in] animatorPalette Animator が評価した現在の骨パレットを参照するハンドル。
/// @param[in] model バインド姿勢を持つモデル。未解決なら null。
/// @param[in] identityFallback どちらの姿勢も無い場合に返す単位行列パレット。
/// @return 解決した骨パレットの非所有ハンドル。
[[nodiscard]] renderer::ResourceHandle<renderer::ConstantBufferTag> ResolveSkinningCB(
    const renderer::ResourceHandle<renderer::ConstantBufferTag>& animatorPalette, const asset::Model* model,
    const renderer::ResourceHandle<renderer::ConstantBufferTag>& identityFallback);

/// @pre Ray 用 LOD の選択後に呼ぶ。現在の姿勢がなければ両方の描画から除外する。
void ExtractSkinnedPose(GameObject& owner, const SkinnedMeshRenderer& skin,
    renderer::ResourceHandle<renderer::ConstantBufferTag> identityPalette,
    const renderer::ResourceManager* resources, renderer::RenderObject& object);

}
}
