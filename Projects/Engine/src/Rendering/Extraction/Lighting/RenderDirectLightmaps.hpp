/// @file    RenderDirectLightmaps.hpp
/// @brief   ビューに有効な静的直接照度の描画入力を公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>

namespace fbzz::scene {
struct RenderViewInputs;

/// @brief メッシュ入力に対応するベイク済みの照度を、このビューの照明入力に追加する。
/// @param[in,out] context 対象シーンと GPU 資源管理器。
/// @param[in] meshes このビューで利用するメッシュと姿勢。
/// @param[in,out] lighting 照度の入力を入れ替えるビューの照明データ。
void CollectDirectLightmapInputs(const RenderViewInputs& context, const renderer::MeshRenderInputs& meshes,
    renderer::LightingRenderInputs& lighting);
}
