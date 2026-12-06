/// @file    RenderPassContext.hpp
/// @brief   Scene の抽出・拡張を Graphics の実行文脈へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

namespace fbzz::physics { class World; }

namespace fbzz::scene {

class Scene;
struct RenderSystemUIOptions;

struct RenderPassContext : renderer::RenderPassContext {
    Scene& scene; ///< パスの実行中に抽出・参照する Scene の非所有参照。
    const physics::World* physicsWorld = nullptr; ///< 物理の診断描画へ渡す非所有参照。物理表示が不要なビューでは null。
    const RenderSystemUIOptions* uiOptions = nullptr; ///< UI 合成と入力に使う呼び出し元ビューの設定。UI を描かない場合は null。
    DebugViewSettings debugView; ///< このビューが重ねる診断表示のスイッチ。値で持つので呼び出し側の寿命に依らない。未指定は既定値。
    RenderPassContext(Scene& source, renderer::IRenderer& device, renderer::ResourceManager& manager,
                      const renderer::Camera& view, const renderer::RenderSettings& options,
                      renderer::ResourceHandle<renderer::RenderTargetTag> target,
                      fbzz::LayerMask mask, renderer::RenderPassHandles& passHandles)
        : renderer::RenderPassContext{ {}, { device, manager, view, options, target, mask, passHandles } }, scene(source) {}
};

} // namespace fbzz::scene
