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
struct RenderPassContext;
FBZZ_ENGINE_API void CollectWaterInputs(RenderPassContext& context, renderer::EffectRenderInputs& output);
}
