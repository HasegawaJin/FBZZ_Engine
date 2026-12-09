/// @file    RenderWaterExtractor.hpp
/// @brief   水面の地形交差・流れ・描画資源の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::scene {
class Scene;
struct EntityID;
struct RenderViewInputs;
/// @brief 水面の地形交差・流れ・材質を解決し、描画入力を output へ追加する。
/// @param[in,out] context ビューの実行文脈。Scene と資源の更新を伴う。
/// @param[out] output 描画入力の追加先。
FBZZ_ENGINE_API void CollectWaterInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output);
}
