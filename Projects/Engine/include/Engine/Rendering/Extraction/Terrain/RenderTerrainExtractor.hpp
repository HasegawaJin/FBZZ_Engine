/// @file    RenderTerrainExtractor.hpp
/// @brief   地形パッチとマテリアル資源の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::math { struct Vector4; }
namespace fbzz::scene {
class Scene;
struct EntityID;
struct RenderPassContext;
/// @return x は根元が生える最低の world Y [m]、y は Horizon によるクリップの有効フラグ。
[[nodiscard]] math::Vector4 GetTerrainGrassWaterClip(Scene& scene);
FBZZ_ENGINE_API void CollectTerrainInputs(RenderPassContext& context, renderer::EffectRenderInputs& output);
}
