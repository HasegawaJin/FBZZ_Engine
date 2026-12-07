/// @file    RenderSceneSync.hpp
/// @brief   描画抽出の前に、描画が読む Component の派生状態を Scene から同期する段。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Api.hpp>

namespace fbzz::scene {
class Scene;
struct DebugViewSettings;

/// @brief 描画抽出・診断パスが読む派生状態を、抽出の前に 1 回だけ同期する。
/// @param[in,out] scene 同期する Scene。呼び出し中は Component の追加・削除をしないこと。
/// @param[in] debugView このビューの診断表示のスイッチ。表示が要るコライダーだけを同期する。
/// @note RenderSystem が呼び出しの先頭で実行する。Editor の停止中 (PhysicsSystem が SimOnly で動かない間) も走る。
/// @note 同期する内容と、作り直しの根拠は次のとおり。
/// @note - 材質 (MaterialComponent): 全スロットの SyncMaterialAsset。根拠は材質パスの版 (参照の版) の変更。
/// @note - 粒子 (ParticleEmitter): SyncParticleMaterialSettings。根拠は settings.materialPath が指す .mat の内容。
/// @note - コライダー: debugView の showColliders / showTerrainCollision / showPhysicsVolumes が有効なときだけ PrepareCollider。
/// @note   根拠は形状パラメータと Transform。診断パスは同期済みの physics::Collider を読むだけにする。
/// @note 抽出と診断パスはここで同期済みの状態を読むだけで、同期を行わない。非アクティブな GameObject は同期しない。
FBZZ_ENGINE_API void SyncRenderSceneState(Scene& scene, const DebugViewSettings& debugView);

} // namespace fbzz::scene
