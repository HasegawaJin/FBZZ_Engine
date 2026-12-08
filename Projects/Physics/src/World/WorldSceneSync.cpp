/// @file    WorldSceneSync.cpp
/// @brief   シーン同期の窓の開閉と、登録の解除に連動するシミュレーション状態の破棄。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include <Physics/World/World.hpp>

namespace fbzz::physics {

void World::BeginSceneSync()
{
    RetireExpiredRegistrations();
    m_broadPhaseDebugSnapshot.reset();
    m_pendingBroadPhaseDebugSnapshot.reset();
    m_scene.BeginSync();
}

void World::EndSceneSync()
{
    RetireExpiredRegistrations();
    m_scene.EndSync();
    m_queryIndex.Refresh(m_scene.Colliders(), m_scene.ColliderLifetimes());
}

void World::RetireExpiredRegistrations()
{
    m_scene.RetireExpired();
    if (!m_scene.PopRetirement()) {
        return;
    }
    // アドレスを再利用した別個体へ接触、warm start、イベントを持ち越さない。
    m_collisionPairs.clear();
    m_contacts.clear();
    m_contactCache = {};
    m_prevEvents.clear();
    m_enterEvents.clear();
    m_stayEvents.clear();
    m_exitEvents.clear();
    m_frameImpacts.clear();
    m_queryIndex.Invalidate();
    m_broadPhaseDebugSnapshot.reset();
    m_pendingBroadPhaseDebugSnapshot.reset();
}

} /// @note namespace fbzz::physics
