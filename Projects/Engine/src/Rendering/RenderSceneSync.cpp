/// @file    RenderSceneSync.cpp
/// @brief   描画抽出の前に、材質・粒子・診断表示用コライダーを同期する段の実体。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Engine/Rendering/RenderSceneSync.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/VolumeComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Physics/ColliderSync.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Physics/Debug/ColliderDebugGeometry.hpp>
#include "../Scene/Systems/VFX/ParticleSimulationHelpers.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace fbzz::scene {

namespace {

/// 材質アセットの読み込みを待つスロットが生まれるたびに進む番号。
/// 「前と同じか」の比較だけに使い、ほかのデータの可視性は要らないので、読み書きとも relaxed (順序なし) で足りる。
/// @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
std::atomic<uint64_t> waitingReferenceRevision{0};

using MaterialSyncRecord = SceneRenderState::MaterialSyncRecord;

/// @brief 材質の読み込みを待つスロットが生まれ得る変更の、いまの番号を読む。
MaterialSyncRecord ReadMaterialSyncInputs(Scene& scene)
{
    MaterialSyncRecord inputs;
    inputs.references = MaterialSlot::WaitingReferenceRevision();
    inputs.components = detail::ComponentStorageAccess<MaterialComponent>::Get(scene).GetStructureRevision();
    inputs.activity = scene.RenderState().GetStaticShadowRevision();
    inputs.hierarchy = scene.GetHierarchyRevision();
    return inputs;
}

/// @brief 前に全件を確かめてから、読み込みを待つスロットが生まれていないか。
/// @param[in] completed 前に確かめ終えたときの記録。
/// @param[in] inputs いまの番号。
bool HasNoNewWork(const MaterialSyncRecord& completed, const MaterialSyncRecord& inputs)
{
    if (completed.references != inputs.references || completed.components != inputs.components) {
        return false;
    }
    // 表示の切り替えで読み込みが要るのは、非アクティブな個体に待つスロットを残したときだけ。
    const bool sameActivity = completed.activity == inputs.activity && completed.hierarchy == inputs.hierarchy;
    return !completed.leftInactive || sameActivity;
}

/// @brief 全件を見て回った後に残った、読み込みを待つスロット。
struct RemainingMaterials {
    bool active = false; ///< アクティブな個体に残ったか。読み込みに失敗したもので、次のフレームも試す。
    bool inactive = false; ///< 非アクティブな個体に残ったか。有効になるまで読まない。
};

/// @brief 非アクティブでない GameObject の MaterialComponent を全スロット同期する。
/// @param[in,out] scene 同期する Scene。
/// @return 読み込めずに残ったスロットの有無。
/// @note 読み込みのコールバックが Component を変更し得るため、Entity の一覧は複製してから走査する。
RemainingMaterials SyncAllMaterials(Scene& scene)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::SyncSceneMaterials");
    RemainingMaterials remaining;
    const auto entities = scene.GetEntities<MaterialComponent>();
    const std::vector<EntityID> candidates(entities.begin(), entities.end());
    for (EntityID id : candidates) {
        // ほとんどのフレームは全件が解決済みで、することがない。親をたどって活性を調べる前に外す。
        MaterialComponent* material = scene.GetComponent<MaterialComponent>(id);
        if (!material || !material->AnySlotNeedsMaterialAssetSync()) {
            continue;
        }
        const GameObject* go = scene.GetGameObject(id);
        if (!go || !go->activeInHierarchy()) {
            remaining.inactive = true;
            continue;
        }
        const std::size_t slotCount = material->SlotCount();
        for (std::size_t slot = 0; slot < slotCount; ++slot) {
            // 戻り値は見ない。読み込みに失敗したスロットは、抽出が代替材質に置き換える。
            (void)material->SyncMaterialAsset(slot);
        }

        // 読み込みのコールバックが Component を動かし得るので、引き直して確かめる。
        const MaterialComponent* synchronized = scene.GetComponent<MaterialComponent>(id);
        if (synchronized && synchronized->AnySlotNeedsMaterialAssetSync()) {
            remaining.active = true;
        }
    }
    return remaining;
}

/// @brief 読み込みを待つスロットが生まれ得る変更があったときだけ、材質を同期する。
/// @param[in,out] scene 同期する Scene。
void SyncSceneMaterials(Scene& scene)
{
    // 番号は見て回る前に読む。見て回る間の変更は、次のフレームで見つかる。
    MaterialSyncRecord inputs = ReadMaterialSyncInputs(scene);
    auto& completed = scene.RenderState().CompletedMaterialSync();
    if (completed && HasNoNewWork(*completed, inputs)) {
        return;
    }

    completed.reset();
    const RemainingMaterials remaining = SyncAllMaterials(scene);
    if (!remaining.active) {
        inputs.leftInactive = remaining.inactive;
        completed = inputs;
    }
}

/// @brief 有効で非アクティブでない粒子エミッターの材質設定を同期する。
/// @param[in,out] scene 同期する Scene。
void SyncSceneParticleMaterials(Scene& scene)
{
    for (EntityID id : scene.GetEntities<ParticleEmitter>()) {
        const GameObject* go = scene.GetGameObject(id);
        ParticleEmitter* emitter = scene.GetComponent<ParticleEmitter>(id);
        if (!go || !emitter || !go->activeInHierarchy() || !emitter->settings.enabled) {
            continue;
        }
        particle_simulation_detail::SyncParticleMaterialSettings(*emitter);
    }
}

/// @brief 型 T のコライダーのうち条件を満たすものを同期する。
/// @tparam T コライダー Component の型。
/// @param[in,out] scene 同期する Scene。
/// @param[in] triggersOnly true なら isTrigger のコライダーだけを同期する。
/// @param[in] requireVolume true なら VolumeComponent を持つ GameObject のものだけを同期する。
template<typename T>
void SyncCollidersOfType(Scene& scene, bool triggersOnly, bool requireVolume)
{
    for (EntityID id : scene.GetEntities<T>()) {
        GameObject* go = scene.GetGameObject(id);
        T* col = scene.GetComponent<T>(id);
        if (!go || !col || !col->enabled || !go->activeInHierarchy()) {
            continue;
        }
        if (triggersOnly && !col->isTrigger) {
            continue;
        }
        if (requireVolume && !go->GetComponent<VolumeComponent>()) {
            continue;
        }
        // 構築できなかったコライダーは、診断パスが collider の null で読み飛ばす。
        if (PrepareCollider(scene, *go, *col)) {
            physics::PrepareColliderDebugGeometry(*col->collider);
        }
    }
}

/// @brief 診断表示に必要なコライダーだけを PrepareCollider で同期する。
/// @param[in,out] scene 同期する Scene。
/// @param[in] debugView 診断表示のスイッチ。
/// @note DebugCollidersPass と PhysicsVolumeDebugPass が描く条件と同じときだけ同期する。
void SyncDebugColliders(Scene& scene, const DebugViewSettings& debugView)
{
    const bool standard = debugView.showColliders;
    const bool volumes = debugView.showPhysicsVolumes;
    if (standard || volumes) {
        // 全コライダー (standard) か、Volume のトリガー (volumes) だけを同期する。
        const bool triggersOnly = !standard;
        const bool requireVolume = !standard;
        SyncCollidersOfType<AabbColliderComponent>(scene, triggersOnly, requireVolume);
        SyncCollidersOfType<BoxColliderComponent>(scene, triggersOnly, requireVolume);
        SyncCollidersOfType<SphereColliderComponent>(scene, triggersOnly, requireVolume);
        SyncCollidersOfType<CapsuleColliderComponent>(scene, triggersOnly, requireVolume);
        SyncCollidersOfType<CylinderColliderComponent>(scene, triggersOnly, requireVolume);
        SyncCollidersOfType<MeshColliderComponent>(scene, triggersOnly, requireVolume);
        SyncCollidersOfType<ConvexHullColliderComponent>(scene, triggersOnly, requireVolume);
    }
    if (debugView.showTerrainCollision || (standard && debugView.colliderFilter.terrain)) {
        SyncCollidersOfType<TerrainColliderComponent>(scene, false, false);
    }
}

} // namespace

uint64_t MaterialSlot::WaitingReferenceRevision()
{
    return waitingReferenceRevision.load(std::memory_order_relaxed);
}

void MaterialSlot::AdvanceWaitingReferenceRevision() noexcept
{
    waitingReferenceRevision.fetch_add(1, std::memory_order_relaxed);
}

void SyncRenderSceneState(Scene& scene, const DebugViewSettings& debugView)
{
    FBZZ_PROFILE_SCOPE("RenderSystem::SyncRenderSceneState");
    SyncSceneMaterials(scene);
    SyncSceneParticleMaterials(scene);
    SyncDebugColliders(scene, debugView);
}

} // namespace fbzz::scene
