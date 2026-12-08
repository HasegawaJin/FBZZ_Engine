/// @file    RenderPassContext.hpp
/// @brief   Scene の抽出・拡張を Graphics の実行文脈へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

namespace fbzz::physics { class World; }

namespace fbzz::scene {

class Scene;
struct RenderSystemUIOptions;

struct RenderPassContext : renderer::RenderPassContext {
    Scene& scene; ///< パスの実行中に抽出・参照する Scene の非所有参照。
    /// @note IRenderer 全体への参照は持たない。Engine のパスは commands (記録)・info (問い合わせ)・resourceOps (資源操作)・rayTracing (加速構造) を使う。
    /// @note フレーム制御・GPU 計測・準備済みスキニングの backend 照合が要る組み立て側 (RenderSystem・スキニング準備) は、IRenderer& を引数で別に受け取る。
    const physics::World* physicsWorld = nullptr; ///< 物理の診断描画へ渡す非所有参照。物理表示が不要なビューでは null。
    const RenderSystemUIOptions* uiOptions = nullptr; ///< UI 合成と入力に使う呼び出し元ビューの設定。UI を描かない場合は null。
    /// @note RenderSystem が呼び出しの先頭で Time::frameCount を 1 度だけ写す。Rendering はこの値だけを読み、Time を直接読まない。
    /// @note renderer::RenderPassInputs::frameStamp は資源管理者のフレームで、これとは別物。
    uint64_t frameCount = 0; ///< 起動からのフレーム数。呼び出し開始時点の Time::frameCount と等しい。1 フレーム 1 回の実行ガードとキャッシュ世代に使う。
    DebugViewSettings debugView; ///< このビューが重ねる診断表示のスイッチ。値で持つので呼び出し側の寿命に依らない。未指定は既定値。
    /// @param[in] source パスの実行中に抽出・参照する Scene。
    /// @param[in] device 4 つの窓口 (commands / info / resourceOps / rayTracing) の実体。文脈より長く生きること。文脈は IRenderer としては保持しない。
    /// @param[in] manager GPU 資源の管理器。
    /// @param[in] view このビューの姿勢・射影。
    /// @param[in] options 当該ビューの設定。
    /// @param[in] target 最終出力先。
    /// @param[in] mask 描画を許すレイヤーのビット集合。
    /// @param[in] passHandles 当該ビューのパス資源。
    RenderPassContext(Scene& source, renderer::IRenderer& device, renderer::ResourceManager& manager,
                      const renderer::Camera& view, const renderer::RenderSettings& options,
                      renderer::ResourceHandle<renderer::RenderTargetTag> target,
                      fbzz::LayerMask mask, renderer::RenderPassHandles& passHandles)
        : renderer::RenderPassContext{ {}, { device, manager, view, options, target, mask, passHandles } }, scene(source) {}
};

} // namespace fbzz::scene
