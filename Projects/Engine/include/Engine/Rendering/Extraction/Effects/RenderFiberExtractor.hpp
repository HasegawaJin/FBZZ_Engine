/// @file    RenderFiberExtractor.hpp
/// @brief   繊維表面・骨・接触・場の描画入力の抽出。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/RenderData/RenderInputsFwd.hpp>
#include <Engine/Api.hpp>
namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::scene {
class Scene;
struct RenderPassContext;
/// @note ラスタライズ用の抽出後に追加する。形状の有無は CPU 上の個数と地形の描画件数で確認し、カメラ、距離、LOD による除外や GPU 転送を行わない。
/// @note 実験 RT の許可なしでは Scene / 材質を走査せず、output を変更しない。
/// @param[in] frameCount 現在のフレーム番号 (RenderPassContext::frameCount)。材質キャッシュの最終使用フレームに使う。
FBZZ_ENGINE_API void ExtractRayFiberSources(Scene& scene, renderer::ResourceManager& resources, renderer::EffectRenderInputs& output,
    bool experimentalRayTracingEnabled = false, uint64_t frameCount = 0);
FBZZ_ENGINE_API void CollectFiberInputs(RenderPassContext& context, renderer::EffectRenderInputs& output);
}
