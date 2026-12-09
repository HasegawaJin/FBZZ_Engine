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
struct RenderViewInputs;
/// @return x は根元が生える最低の world Y [m]、y は Horizon によるクリップの有効フラグ。
[[nodiscard]] math::Vector4 GetTerrainGrassWaterClip(Scene& scene);
/// @brief 地形のパッチとレイヤー材質を解決し、描画入力を output へ追加する。
/// @param[in,out] context ビューの実行文脈。Scene と資源の更新を伴う。
/// @param[out] output 描画入力の追加先。
FBZZ_ENGINE_API void CollectTerrainInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output);
}
