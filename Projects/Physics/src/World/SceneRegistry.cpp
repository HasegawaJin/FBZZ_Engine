/// @file    SceneRegistry.cpp
/// @brief   剛体・コライダー・ボリュームの登録スロットの更新と再利用。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include <Physics/World/SceneRegistry.hpp>
#include "RegistrationSlots.hpp"
#include <utility>

namespace fbzz::physics {

using registration_detail::AcquireVacantSlot;
using registration_detail::FindSlotAtHandleIndex;
using registration_detail::FindSlotWithGeneration;
using registration_detail::MakeRegistrationHandle;

BodyHandle SceneRegistry::SyncBody(BodyHandle previousHandle, RigidBody* body)
{
    if (!body) {
        return {};
    }
    if (const BodySlot* previousSlot = FindSlotAtHandleIndex(m_bodyPool, previousHandle);
        previousSlot && previousSlot->body && previousSlot->lifetime.expired()) {
        RetireExpired();
    }

    const auto updateBodySlot = [body](BodySlot& bodySlot) {
        bodySlot.body = body;
        bodySlot.lifetime = body->ObserveLifetime();
        bodySlot.touched = true;
    };

    if (BodySlot* matchingSlot = FindSlotWithGeneration(m_bodyPool, previousHandle);
        matchingSlot && matchingSlot->body && !matchingSlot->touched) {
        updateBodySlot(*matchingSlot);
        return previousHandle;
    }

    // Scene 側でハンドルが失われても、生存中の同一個体は未申告の既存スロットに再接続する。
    for (size_t slotIndex = 0; slotIndex < m_bodyPool.size(); ++slotIndex) {
        BodySlot& bodySlot = m_bodyPool[slotIndex];
        if (bodySlot.body != body) {
            continue;
        }
        if (bodySlot.lifetime.expired()) {
            RetireExpired();
            return SyncBody({}, body);
        }
        if (!bodySlot.touched) {
            updateBodySlot(bodySlot);
            return MakeRegistrationHandle<BodyHandle>(slotIndex, bodySlot.generation);
        }
    }

    const size_t vacantSlotIndex = AcquireVacantSlot(m_bodyPool, [](const BodySlot& bodySlot) {
        return !bodySlot.body;
    });
    BodySlot& bodySlot = m_bodyPool[vacantSlotIndex];
    updateBodySlot(bodySlot);
    m_sceneChanged = true;
    return MakeRegistrationHandle<BodyHandle>(vacantSlotIndex, bodySlot.generation);
}

ColliderHandle SceneRegistry::SyncCollider(ColliderHandle previousHandle, ColliderInstance collider)
{
    if (!collider.collider) {
        return {};
    }
    if (const ColliderSlot* previousSlot = FindSlotAtHandleIndex(m_colliderPool, previousHandle);
        previousSlot && previousSlot->occupied && !previousSlot->lifetime.IsAlive(previousSlot->collider)) {
        RetireExpired();
    }

    const ColliderLifetime instanceLifetime{
        collider.collider->ObserveLifetime(),
        collider.body ? collider.body->ObserveLifetime() : std::weak_ptr<const void>{},
    };
    // Physics 単体でも形状の慣性と AABB の回転制約を反映する。
    if (collider.body) {
        collider.body->SetInertiaFromCollider(collider.collider);
    }

    const auto updateColliderSlot = [this, &collider, &instanceLifetime](ColliderSlot& colliderSlot) {
        colliderSlot.collider = std::move(collider);
        colliderSlot.lifetime = instanceLifetime;
        colliderSlot.occupied = true;
        colliderSlot.touched = true;
        // 非所有の形状は同期前に直接更新できるので、既存スロットでも接触の再検出が必要。
        m_sceneChanged = true;
    };

    if (ColliderSlot* matchingSlot = FindSlotWithGeneration(m_colliderPool, previousHandle);
        matchingSlot && matchingSlot->occupied && !matchingSlot->touched) {
        updateColliderSlot(*matchingSlot);
        return previousHandle;
    }

    for (size_t slotIndex = 0; slotIndex < m_colliderPool.size(); ++slotIndex) {
        ColliderSlot& colliderSlot = m_colliderPool[slotIndex];
        if (!colliderSlot.occupied || colliderSlot.collider.collider != collider.collider) {
            continue;
        }
        if (!colliderSlot.lifetime.IsAlive(colliderSlot.collider)) {
            RetireExpired();
            return SyncCollider({}, std::move(collider));
        }
        if (!colliderSlot.touched) {
            updateColliderSlot(colliderSlot);
            return MakeRegistrationHandle<ColliderHandle>(slotIndex, colliderSlot.generation);
        }
    }

    const size_t vacantSlotIndex = AcquireVacantSlot(m_colliderPool, [](const ColliderSlot& colliderSlot) {
        return !colliderSlot.occupied;
    });
    ColliderSlot& colliderSlot = m_colliderPool[vacantSlotIndex];
    updateColliderSlot(colliderSlot);
    return MakeRegistrationHandle<ColliderHandle>(vacantSlotIndex, colliderSlot.generation);
}

VolumeHandle SceneRegistry::SyncVolume(VolumeHandle previousHandle, std::unique_ptr<Volume> volume)
{
    if (!volume) {
        return {};
    }

    if (VolumeSlot* matchingSlot = FindSlotWithGeneration(m_volumePool, previousHandle);
        matchingSlot && matchingSlot->volume && !matchingSlot->touched) {
        matchingSlot->volume = std::move(volume);
        matchingSlot->touched = true;
        return previousHandle;
    }

    const size_t vacantSlotIndex = AcquireVacantSlot(m_volumePool, [](const VolumeSlot& volumeSlot) {
        return !volumeSlot.volume;
    });
    VolumeSlot& volumeSlot = m_volumePool[vacantSlotIndex];
    volumeSlot.volume = std::move(volume);
    volumeSlot.touched = true;
    m_sceneChanged = true;
    return MakeRegistrationHandle<VolumeHandle>(vacantSlotIndex, volumeSlot.generation);
}

void SceneRegistry::AddConstraint(std::unique_ptr<Constraint> constraint)
{
    m_constraints.Add(std::move(constraint));
}

ConstraintHandle SceneRegistry::SyncConstraint(ConstraintHandle handle, std::unique_ptr<Constraint> constraint)
{
    const ConstraintHandle synced = m_constraints.Sync(handle, std::move(constraint));
    if (synced.IsValid()) {
        m_sceneChanged = true;
    }
    return synced;
}

bool SceneRegistry::KeepConstraint(ConstraintHandle handle)
{
    return m_constraints.Keep(handle);
}

Constraint* SceneRegistry::FindConstraint(ConstraintHandle handle) const
{
    return m_constraints.Find(handle);
}

void SceneRegistry::RemoveConstraint(ConstraintHandle handle)
{
    if (m_constraints.Remove(handle)) {
        m_sceneChanged = true;
    }
}

const std::vector<Constraint*>& SceneRegistry::GetConstraints() const
{
    return m_constraints.Active();
}

} /// @note namespace fbzz::physics
