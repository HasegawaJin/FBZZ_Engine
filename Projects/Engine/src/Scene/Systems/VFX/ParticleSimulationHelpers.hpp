/// @file    ParticleSimulationHelpers.hpp
/// @brief   CPU 更新と GPU 投入で共有する粒子の発生・境界計算。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp>
namespace fbzz::scene {
class GameObject;
struct AnimatorComponent;
struct Transform;
}
namespace fbzz::scene::particle_simulation_detail {
/// @brief エミッターの材質 (.mat) を引く。未設定なら既定の粒子材質を引く。
/// @param[in,out] emitter 対象のエミッター。解決した結果を runtime.materialReference へ控える。
/// @return 材質のハンドル。読めなければ無効。
/// @note 参照もアセットの版も変わらない間は、ファイルを調べずに控えを返す。Unload で実体が消えていれば読み直す。
asset::AssetHandle<asset::MaterialAsset> AcquireParticleMaterial(ParticleEmitter& emitter);
/// @brief 粒子の設定値の下限丸めと、材質 (.mat) の CPU 設定の取り込みを行う。GPU を確保せず時刻を進めない。
/// @param[in,out] emitter 同期するエミッター。settings は丸めるだけで、.mat の内容は runtime へ書く。
/// @note 作り直しの根拠: settings.materialPath (空なら既定の粒子材質) が指す .mat の内容。中身は毎回ハンドルから読むので、.mat の再インポートも次の呼び出しで反映する。
/// @note 呼び出しは更新の同期段に限る (ParticleSimulationSystem と RenderSystem 先頭の SyncRenderSceneState)。描画抽出の途中からは呼ばない。
void SyncParticleMaterialSettings(ParticleEmitter& emitter);
/// @note MeshSurface の点群を settings.meshShapePath / meshShapeIndex の変更に合わせて作り直す。更新の同期段から呼ぶ。
void SyncMeshShapePoints(ParticleEmitter& emitter);
float Clamp01(float value);
float EmitRateCurveScale(const ParticleEmitter& emitter);
const AnimatorComponent* FindParticleAnimator(GameObject& object);
void InitGpuSpawnEntry(GpuSpawnEntry& entry, ParticleEmitter& emitter, const Transform& transform,
    const AnimatorComponent* animator);
void UpdateParticleBounds(ParticleEmitter& emitter, const Transform& transform);
}
