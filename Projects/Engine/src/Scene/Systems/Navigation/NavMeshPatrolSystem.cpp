/// @file    NavMeshPatrolSystem.cpp
/// @brief   巡回点を解決し、送信間隔を制限して NavMesh の目的地を更新する。
/// @author  Hasegawa Jin
/// @date    2026-06-17
#include <Engine/Scene/Systems/Navigation/NavMeshPatrolSystem.hpp>

#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Scene/ControlPoints/NavigationControlPoints.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/AI/BehaviorTreeComponent.hpp>
#include <Engine/Scene/Systems/Navigation/NavMeshSensorSystem.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <algorithm>
#include <cmath>

namespace fbzz::scene {
namespace {

void AdvanceWaypoint(NavMeshPatrolComponent& patrol, std::size_t count)
{
    if (count <= 1) {
        return;
    }
    if (patrol.mode == NavMeshPatrolComponent::Mode::LOOP) {
        patrol.currentIndex = (patrol.currentIndex + 1) % count;
        return;
    }

    if (patrol.currentIndex == 0) {
        patrol.direction = 1;
    } else if (patrol.currentIndex == count - 1) {
        patrol.direction = -1;
    }
    patrol.currentIndex = static_cast<std::size_t>(
        static_cast<int>(patrol.currentIndex) + patrol.direction);
}

void ApplyWaypointSpeed(NavMeshAgentComponent& agent, float speed)
{
    if (speed > 0.0f) {
        agent.maxSpeed = speed;
    }
}

const NavMeshPatrolPointValue* SelectCurrentPoint(
    NavMeshPatrolComponent& patrol,
    const NavMeshPatrolPointSnapshot& snapshot,
    bool hasStableBindings)
{
    if (snapshot.points.empty()) {
        return nullptr;
    }
    if (!hasStableBindings) {
        if (patrol.currentIndex >= snapshot.points.size()) {
            patrol.currentIndex = 0;
        }
        return &snapshot.points[patrol.currentIndex];
    }

    if (patrol.currentWaypointId == 0) {
        if (patrol.currentIndex >= snapshot.points.size()) {
            patrol.currentIndex = 0;
        }
        patrol.currentWaypointId = snapshot.points[patrol.currentIndex].stableId;
        return &snapshot.points[patrol.currentIndex];
    }

    const auto found = std::find_if(snapshot.points.begin(), snapshot.points.end(),
        [&patrol](const NavMeshPatrolPointValue& point) {
            return point.stableId == patrol.currentWaypointId;
        });
    if (found == snapshot.points.end()) {
        return nullptr;
    }
    patrol.currentIndex = static_cast<std::size_t>(found - snapshot.points.begin());
    return &*found;
}

void SyncCurrentBinding(NavMeshPatrolComponent& patrol,
    const NavMeshPatrolPointSnapshot& snapshot, bool hasStableBindings)
{
    if (!hasStableBindings || snapshot.points.empty()
        || patrol.currentIndex >= snapshot.points.size()) {
        return;
    }
    patrol.currentWaypointId = snapshot.points[patrol.currentIndex].stableId;
}

void SubmitDestination(NavMeshPatrolComponent& patrol,
    NavMeshAgentComponent& agent, const NavMeshPatrolPointValue& point,
    bool trackLiveBinding)
{
    agent.SetDestination(point.worldPosition);
    ApplyWaypointSpeed(agent, point.speed);
    if (trackLiveBinding) {
        patrol.lastSubmittedPosition = point.worldPosition;
        patrol.hasSubmittedPosition = true;
        patrol.liveRepathTimer = 0.0f;
    }
}

void StopPatrolDestination(NavMeshPatrolComponent& patrol, NavMeshAgentComponent& agent)
{
    agent.Stop();
    patrol.started = false;
    patrol.waiting = false;
    patrol.waitTimer = 0.0f;
    patrol.hasSubmittedPosition = false;
    patrol.liveRepathTimer = 0.0f;
}

void ReportInvalidPatrolInput(NavMeshPatrolComponent& patrol, EntityID entity,
    const NavMeshPatrolPointSnapshot& snapshot)
{
    if (snapshot.inputSignature == patrol.lastDiagnosticSignature) {
        return;
    }
    patrol.lastDiagnosticSignature = snapshot.inputSignature;
    FBZZ_LOG_ERROR("NavMeshPatrolSystem: invalid patrol input on entity %u:%u (status=%u, resolve=%u).",
        entity.index, entity.generation, static_cast<unsigned>(snapshot.status),
        static_cast<unsigned>(snapshot.resolveStatus));
}

} // namespace

ComponentAccess NavMeshPatrolSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<NavMeshSensorComponent, TargetPointComponent, BehaviorTreeComponent>()
        .Writes<NavMeshPatrolComponent, NavMeshAgentComponent, Transform>();
}

OrderingHints NavMeshPatrolSystem::GetOrder() const
{
    return OrderingHints{}.After<NavMeshSensorSystem>();
}

void NavMeshPatrolSystem::Update(SystemContext& ctx)
{
    Scene& scene = ctx.scene;
    if (scene.GetEntities<NavMeshPatrolComponent>().empty()) {
        return;
    }
    const float dt = ctx.dt;
    FlushWorldTransforms(scene);
    for (const EntityID eid : scene.GetEntities<NavMeshPatrolComponent>()) {
        auto* patrol = scene.GetComponent<NavMeshPatrolComponent>(eid);
        auto* agent = scene.GetComponent<NavMeshAgentComponent>(eid);
        auto* go = scene.GetGameObject(eid);
        if (!patrol || !agent || !go || !go->activeInHierarchy()
            || !patrol->enabled || !agent->enabled) {
            continue;
        }
        // 追跡対象がある間は、追跡 (SetTarget) を優先して巡回を進めない。
        if (agent->target.IsAssigned()) {
            continue;
        }
        // 読込済みの行動ツリーが巡回を制御し、Patrol アクションの許可を次の判断まで保持する。
        if (const auto* bt = scene.GetComponent<BehaviorTreeComponent>(eid); bt && bt->runtime && !bt->patrolRequested) {
            continue;
        }

        // 巡回点を解決する。入力が不正なら診断を出して目的地を止め、点が無ければ (参照を持つ設定のときだけ) 止めて飛ばす。
        const NavMeshPatrolPointSnapshot snapshot = ResolveNavMeshPatrolPoints(
            scene, eid, *patrol, ControlPointReadContext::RUNTIME);
        if (!snapshot.valid) {
            ReportInvalidPatrolInput(*patrol, eid, snapshot);
            StopPatrolDestination(*patrol, *agent);
            continue;
        }
        patrol->lastDiagnosticSignature = 0;
        const bool hasStableBindings = ControlPointTraitsOf(*patrol).targetObjects;
        if (snapshot.points.empty()) {
            if (hasStableBindings) {
                StopPatrolDestination(*patrol, *agent);
            }
            continue;
        }
        // 現在の巡回点を選ぶ。参照を持つ巡回点では、LIVE モードのときに参照先の移動へ追従する。
        const bool trackLiveBinding = hasStableBindings
            && patrol->pointRuntimeMode == ControlPointRuntimeMode::LIVE;
        const NavMeshPatrolPointValue* current = SelectCurrentPoint(
            *patrol, snapshot, hasStableBindings);
        if (!current) {
            StopPatrolDestination(*patrol, *agent);
            continue;
        }

        // 待機中は時間を減らし、終わったら次の巡回点へ進めて目的地を出し直す。
        if (patrol->waiting) {
            patrol->waitTimer -= dt;
            if (patrol->waitTimer > 0.0f) {
                continue;
            }
            patrol->waiting = false;
            AdvanceWaypoint(*patrol, snapshot.points.size());
            SyncCurrentBinding(*patrol, snapshot, hasStableBindings);
            current = SelectCurrentPoint(*patrol, snapshot, hasStableBindings);
            if (current) {
                SubmitDestination(*patrol, *agent, *current, trackLiveBinding);
            }
            continue;
        }

        // 初回は現在の巡回点を目的地として出す。
        if (!patrol->started) {
            patrol->started = true;
            SubmitDestination(*patrol, *agent, *current, trackLiveBinding);
            continue;
        }

        // LIVE の参照先が一定の間隔・距離以上動いたら、目的地を出し直して再パスさせる。
        if (trackLiveBinding) {
            patrol->liveRepathTimer += dt;
            const float minimumInterval = (std::max)(0.0f, patrol->liveRepathInterval);
            const float minimumDistance = (std::max)(0.0f, patrol->liveRepathDistance);
            const math::Vector3 delta = current->worldPosition - patrol->lastSubmittedPosition;
            const float distanceSquared = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
            if (patrol->hasSubmittedPosition && patrol->liveRepathTimer >= minimumInterval
                && std::isfinite(distanceSquared) && distanceSquared > 0.0f
                && distanceSquared >= minimumDistance * minimumDistance) {
                SubmitDestination(*patrol, *agent, *current, true);
                continue;
            }
        }

        // 目的地へ到達したら、待ち時間があれば待機へ移り、無ければ次の巡回点へ進めて目的地を出す。
        if (agent->destinationReached && !agent->hasDestination) {
            if (current->waitTime > 0.0f) {
                patrol->waiting = true;
                patrol->waitTimer = current->waitTime;
            } else {
                AdvanceWaypoint(*patrol, snapshot.points.size());
                SyncCurrentBinding(*patrol, snapshot, hasStableBindings);
                current = SelectCurrentPoint(*patrol, snapshot, hasStableBindings);
                if (current) {
                    SubmitDestination(*patrol, *agent, *current, trackLiveBinding);
                }
            }
        }
    }
}

} // namespace fbzz::scene
