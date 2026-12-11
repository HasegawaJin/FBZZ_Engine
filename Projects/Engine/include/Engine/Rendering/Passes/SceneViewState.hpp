/// @file    SceneViewState.hpp
/// @brief   Engine のパスが読む、Scene 側の入力 5 つ (Scene・物理世界・UI 設定・フレーム数・診断表示) を 1 つにまとめた部品型。
/// @author  Hasegawa Jin
/// @date    2026-12-11

/// @note scene::RenderViewInputs はこの型を基底として継承する。保存先そのものが部品の型なので、参照の束を別に作らない。
/// @note パスは Plan / Inputs に `const SceneViewState&` と書いて読む (取り出しは Graphics の PassPartSource が入力の基底型として行う)。
/// @note frameCount は毎フレーム変わる。Plan に置くと中身が毎回変わり、計画の省略は効かない。Inputs (Run) に置くこと。
#pragma once
#include <Engine/Rendering/DebugViewSettings.hpp>

#include <cstdint>

namespace fbzz::physics { class World; }

namespace fbzz::scene {

class Scene;
struct RenderSystemUIOptions;

/// @brief Engine のパスが Graphics の入力へ足して読む Scene 側の入力。
struct SceneViewState {
    Scene& scene; ///< パスの実行中に抽出・参照する Scene の非所有参照。
    const physics::World* physicsWorld = nullptr; ///< 物理の診断描画へ渡す非所有参照。物理表示が不要なビューでは null。
    const RenderSystemUIOptions* uiOptions = nullptr; ///< UI 合成と入力に使う呼び出し元ビューの設定。UI を描かない場合は null。
    /// @note RenderSystem が呼び出しの先頭で Time::frameCount を 1 度だけ写す。Rendering はこの値だけを読み、Time を直接読まない。
    /// @note renderer::RenderPassInputs::frameStamp は資源管理者のフレームで、これとは別物。
    uint64_t frameCount = 0; ///< 起動からのフレーム数。呼び出し開始時点の Time::frameCount と等しい。1 フレーム 1 回の実行ガードとキャッシュ世代に使う。
    DebugViewSettings debugView; ///< このビューが重ねる診断表示のスイッチ。値で持つので呼び出し側の寿命に依らない。未指定は既定値。
};

} // namespace fbzz::scene
