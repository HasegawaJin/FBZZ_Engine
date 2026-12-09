/// @file    RenderMeshTrailExtractor.hpp
/// @brief   メッシュ残像の過去姿勢と材質資源の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::scene {
class Scene;
struct RenderViewInputs;
/// @brief メッシュ残像の過去姿勢を更新し、サンプルごとの描画入力を output へ追加する。
/// @param[in,out] context ビューの実行文脈。Scene と資源の更新を伴う。
/// @param[out] output 描画入力の追加先。
FBZZ_ENGINE_API void CollectMeshTrailInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output);
}
