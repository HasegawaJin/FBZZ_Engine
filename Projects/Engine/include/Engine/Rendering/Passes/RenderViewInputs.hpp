/// @file    RenderViewInputs.hpp
/// @brief   Scene の抽出・拡張を Graphics の実行文脈へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Engine/Rendering/Passes/SceneViewState.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

namespace fbzz::scene {

/// @brief Graphics の入力に、Scene 側の入力 (SceneViewState) を足した 1 ビュー分の実行文脈。
/// @note SceneViewState は基底なので、scene・physicsWorld・uiOptions・frameCount・debugView は今までどおり `context.scene` のように読める。
/// @note パスが読む部品としても、基底型として取り出せる (RenderPassWith の Plan / Inputs に `const SceneViewState&` と書く)。
/// @note IRenderer 全体への参照は持たない。Engine のパスは commands (記録)・info (問い合わせ)・resourceOps (資源操作)・rayTracing (加速構造) を使う。
/// @note フレーム制御・GPU 計測・準備済みスキニングの backend 照合が要る組み立て側 (RenderSystem・スキニング準備) は、IRenderer& を引数で別に受け取る。
struct RenderViewInputs : renderer::RenderViewInputs, SceneViewState {
    /// @param[in] source パスの実行中に抽出・参照する Scene。
    /// @param[in] binding デバイスの窓口・資源管理器・カメラ・設定・出力先・レイヤー・パス資源をまとめた束縛。デバイスなど借用物は文脈より長く生きること。文脈は IRenderer としては保持しない。
    /// @note 作り方: RenderViewInputs context(scene, { device, resources, camera, settings, outputRT, cullingMask, handles })。
    RenderViewInputs(Scene& source, const renderer::RenderPassBinding& binding)
        : renderer::RenderViewInputs{ {}, binding }, SceneViewState{ source } {}
};

} // namespace fbzz::scene
