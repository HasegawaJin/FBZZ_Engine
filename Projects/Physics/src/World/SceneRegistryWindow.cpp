/// @file    SceneRegistryWindow.cpp
/// @brief   シーン同期の開始・確定、寿命切れと未申告スロットの解除、非所有ビューの再構築。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include <Physics/World/SceneRegistry.hpp>
#include "RegistrationSlots.hpp"
#include <utility>

namespace fbzz::physics {

using registration_detail::NextRegistrationGeneration;

namespace {

template<typename Slots>
void ResetSyncMarks(Slots& slots)
{
    for (auto& slot : slots) {
        slot.touched = false;
    }
}

} /// @note namespace

void SceneRegistry::BeginSync()
{
    m_sceneChanged = false;
    ResetSyncMarks(m_bodyPool);
    ResetSyncMarks(m_colliderPool);
    ResetSyncMarks(m_volumePool);
    m_constraints.BeginSceneSync();
}

void SceneRegistry::EndSync()
{
    for (BodySlot& bodySlot : m_bodyPool) {
        if (bodySlot.touched || !bodySlot.body) {
            continue;
        }
        bodySlot.body = nullptr;
        bodySlot.generation = NextRegistrationGeneration(bodySlot.generation);
        m_sceneChanged = true;
    }

    for (ColliderSlot& colliderSlot : m_colliderPool) {
        if (colliderSlot.touched || !colliderSlot.occupied) {
            continue;
        }
        colliderSlot.collider = {};
        colliderSlot.occupied = false;
        colliderSlot.generation = NextRegistrationGeneration(colliderSlot.generation);
        m_sceneChanged = true;
    }

    m_volumes.clear();
    for (VolumeSlot& volumeSlot : m_volumePool) {
        if (!volumeSlot.volume) {
            continue;
        }
        if (volumeSlot.touched) {
            m_volumes.push_back(volumeSlot.volume.get());
        } else {
            volumeSlot.volume.reset();
            volumeSlot.generation = NextRegistrationGeneration(volumeSlot.generation);
            m_sceneChanged = true;
        }
    }

    if (m_constraints.EndSceneSync()) {
        m_sceneChanged = true;
    }
    RebuildViews();
}

void SceneRegistry::RetireExpired()
{
    bool borrowedRegistrationsRetired = false;
    for (BodySlot& bodySlot : m_bodyPool) {
        if (!bodySlot.body || !bodySlot.lifetime.expired()) {
            continue;
        }
        bodySlot.body = nullptr;
        bodySlot.lifetime.reset();
        bodySlot.generation = NextRegistrationGeneration(bodySlot.generation);
        borrowedRegistrationsRetired = true;
    }

    for (ColliderSlot& colliderSlot : m_colliderPool) {
        if (!colliderSlot.occupied || colliderSlot.lifetime.IsAlive(colliderSlot.collider)) {
            continue;
        }
        colliderSlot.collider = {};
        colliderSlot.lifetime = {};
        colliderSlot.occupied = false;
        colliderSlot.generation = NextRegistrationGeneration(colliderSlot.generation);
        borrowedRegistrationsRetired = true;
    }

    if (m_constraints.RetireExpired()) {
        m_sceneChanged = true;
    }

    if (!borrowedRegistrationsRetired) {
        return;
    }
    m_sceneChanged = true;
    m_retirementPending = true;
    RebuildViews();
}

bool SceneRegistry::PopRetirement()
{
    return std::exchange(m_retirementPending, false);
}

void SceneRegistry::RebuildViews()
{
    m_bodies.clear();
    for (const BodySlot& bodySlot : m_bodyPool) {
        if (bodySlot.body) {
            m_bodies.push_back(bodySlot.body);
        }
    }

    m_colliders.clear();
    m_colliderLifetimes.clear();
    for (const ColliderSlot& colliderSlot : m_colliderPool) {
        if (colliderSlot.occupied) {
            m_colliders.push_back(colliderSlot.collider);
            m_colliderLifetimes.push_back(colliderSlot.lifetime);
        }
    }
}

} /// @note namespace fbzz::physics
