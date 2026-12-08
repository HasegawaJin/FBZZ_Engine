/// @file    RenderDirectionalShadowBake.hpp
/// @brief   抽出済みのビューとベイクされた静的深度を結び付ける。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::renderer { struct ShadowBounds; struct PreparedShadows; }
namespace fbzz::scene {
struct RenderPassContext;

/// @note 現在の要求が Game View のスナップショットを待っていれば取り込み、静止した太陽に合う常駐ベイクを描画入力へ渡す。
/// @note 取り込んだ snapshot などの GPU 資源を参照する状態は context.resources の持ち主が持つ。テストから呼べるよう公開する。
FBZZ_ENGINE_API void PrepareDirectionalShadowBakeForRender(RenderPassContext& context, EntityID light,
    const renderer::ShadowBounds& sceneBounds, const math::Vector3& lightDirection,
    float shadowBias, const renderer::PreparedShadows& shadows);

} // namespace fbzz::scene
