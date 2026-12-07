/// @file    RenderParticleExtractor.hpp
/// @brief   粒子の物理更新・アセット解決と GPU 更新要求の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::scene {
class Scene;
struct RenderPassContext;
FBZZ_ENGINE_API void CollectParticleInputs(RenderPassContext& context, renderer::EffectRenderInputs& output);
}
