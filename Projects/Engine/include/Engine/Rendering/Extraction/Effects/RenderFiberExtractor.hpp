/// @file    RenderFiberExtractor.hpp
/// @brief   繊維表面・骨・接触・場の描画入力の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::scene {
class Scene;
struct RenderPassContext;
FBZZ_ENGINE_API void CollectFiberInputs(RenderPassContext& context, renderer::EffectRenderInputs& output);
}
