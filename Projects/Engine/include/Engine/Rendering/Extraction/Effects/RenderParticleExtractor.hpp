/// @file    RenderParticleExtractor.hpp
/// @brief   粒子の物理更新・アセット解決と GPU 更新要求の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::renderer { struct RenderPassOutputs; }
namespace fbzz::scene {
class Scene;
struct RenderViewInputs;
/// @brief 粒子エミッターの更新と見た目の解決を行い、描画入力と GPU 更新要求を output へ追加する。
/// @param[in,out] context ビューの実行文脈。Scene と資源の更新を伴う。
/// @param[out] output 描画入力の追加先。
FBZZ_ENGINE_API void CollectParticleInputs(const RenderViewInputs& context, renderer::RenderPassOutputs& out, renderer::EffectRenderInputs& output);
}
