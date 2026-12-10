/// @file    NavMeshSensorSystem.cpp
/// @brief   NavMeshSensorComponent の視野角・距離・遮蔽判定を評価し、検知状態の変化を。
/// @author  Hasegawa Jin
/// @date    2026-06-17
///
/// @note Script コールバック (OnNavMeshTargetSpotted/Lost) で通知する。
/// @note autoChase 中は同 GO の NavMeshAgentComponent と連携し、見失った直後は
/// @note 最後に見えた位置まで一度だけ移動させてから巡回などへ戻れるようにする。
#include "Engine/Scene/Systems/Navigation/NavMeshSensorSystem.hpp"
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/GameObject.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp"
#include "Engine/Scene/Components/AI/BehaviorTreeComponent.hpp"
#include "Engine/Scene/Scripting/ScriptComponent.hpp"
#include <Physics/World/World.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cmath>
#include <string>
#include <vector>

namespace fbzz::scene {

namespace {

constexpr float kPi = 3.14159265358979323846f;

void NotifyScripts(Scene& scene, EntityID eid, GameObject& go, void (Script::*callback)(), ScriptCallbackKind kind)
{
    auto* scriptComp = scene.GetComponent<ScriptComponent>(eid);
    if (!scriptComp) {
        return;
    }
    for (auto& entry : scriptComp->scripts) {
        if (!entry.script || !entry.script->enabled) {
            continue;
        }
        entry.script->SetContext(&scene, &go);
        entry.script->ExecuteProfiledCallback(callback, kind, "NavMesh sensor callback");
    }
}

/// センサー 1 個の更新に使う参照。
struct SensorRef {
    Scene& scene; ///< センサーが属する Scene。
    EntityID eid; ///< センサーの個体。
    GameObject& go; ///< センサーの GameObject。
    NavMeshSensorComponent& sensor; ///< センサーのコンポーネント。
    bool autoChase; ///< 自動追跡を行うか (Behavior Tree が Agent を持つ間は false)。
};

/// @brief 検知状態をクリアして Lost を通知し、autoChase なら最後に見えた位置へ向かわせる。
void ForgetTarget(const SensorRef& ref)
{
    NavMeshSensorComponent& sensor = ref.sensor;
    sensor.targetVisible  = false;
    sensor.detectedTarget = EntityID::INVALID;
    sensor.memoryTimer    = 0.0f;
    NotifyScripts(ref.scene, ref.eid, ref.go, &Script::OnNavMeshTargetLost, ScriptCallbackKind::NAV_TARGET_LOST);
    if (ref.autoChase) {
        if (auto* agent = ref.scene.GetComponent<NavMeshAgentComponent>(ref.eid)) {
            agent->SetDestination(sensor.lastKnownTargetPos);
        }
    }
}

/// @brief scanInterval: 指定秒数ごとにのみ検知チェックを実行する。今フレームの検知をスキップするなら true。
bool SkipScanThisFrame(const SensorRef& ref, float dt)
{
    NavMeshSensorComponent& sensor = ref.sensor;
    if (sensor.scanInterval <= 0.0f) {
        return false;
    }
    sensor.scanTimer -= dt;
    if (sensor.scanTimer > 0.0f) {
        // スキャンスキップ中も memoryTimer は減算し続ける
        if (sensor.targetVisible && sensor.memoryTime > 0.0f) {
            sensor.memoryTimer -= dt;
            if (sensor.memoryTimer <= 0.0f) {
                ForgetTarget(ref);
            }
        }
        return true;
    }
    sensor.scanTimer = sensor.scanInterval;
    return false;
}

/// @brief targetTag を持つ最初の有効な GameObject を探す。
/// @note 親ごと無効化された対象は «居ない» として扱う (シーン全体を走査して自前で探す)。
GameObject* FindTargetByTag(Scene& scene, const std::string& tag)
{
    if (tag.empty()) {
        return nullptr;
    }
    for (auto& candidate : scene.GameObjects()) {
        if (candidate.tag == tag && candidate.activeInHierarchy()) {
            return &candidate;
        }
    }
    return nullptr;
}

/// @brief 高さ・距離・視野角・(任意で) 遮蔽の順に判定して、対象が見えているかを返す。
bool IsTargetDetected(const NavMeshSensorComponent& sensor, const GameObject& go,
                      const GameObject& targetGo, const physics::World* world)
{
    const math::Vector3 origin    = go.transform.worldPosition;
    const math::Vector3 targetPos = targetGo.transform.worldPosition;

    // heightThreshold: Y 差が閾値を超えたら検知しない (0 = 無制限)
    const bool heightOk = (sensor.heightThreshold <= 0.0f) ||
                          (std::abs(targetPos.y - origin.y) <= sensor.heightThreshold);
    if (!heightOk) {
        return false;
    }
    math::Vector3 toTarget = targetPos - origin;
    toTarget.y = 0.0f;
    const float dist = toTarget.Length();
    if (!(dist > 0.0001f && dist <= sensor.viewDistance)) {
        return false;
    }
    const math::Vector3 dir = toTarget * (1.0f / dist);
    math::Vector3 forward = go.transform.forward;
    forward.y = 0.0f;
    if (!(forward.LengthSq() > 0.0001f)) {
        return false;
    }
    forward = forward.Normalized();
    const float cosHalfAngle = std::cos(sensor.viewAngleDeg * 0.5f * (kPi / 180.0f));
    if (!(math::Vector3::Dot(forward, dir) >= cosHalfAngle)) {
        return false;
    }
    if (sensor.useLineOfSight && world) {
        // 目線の高さを軽く持ち上げてから Raycast する (地面との誤交差を避ける)
        const math::Vector3 eyePos = origin + math::Vector3::UP * 0.5f;
        physics::RaycastHit hit;
        if (world->Query().Raycast(eyePos, dir, dist, hit)) {
            return hit.distance >= dist - 0.1f;
        }
    }
    return true;
}

/// @brief 視界内: memoryTimer をリセットして検知状態を維持し、初検知なら Spotted を通知する。
void OnTargetSeen(const SensorRef& ref, GameObject& targetGo, bool wasVisible)
{
    NavMeshSensorComponent& sensor = ref.sensor;
    sensor.targetVisible      = true;
    sensor.detectedTarget     = targetGo.GetID();
    sensor.lastKnownTargetPos = targetGo.transform.worldPosition;
    sensor.memoryTimer        = sensor.memoryTime;

    if (!wasVisible) {
        NotifyScripts(ref.scene, ref.eid, ref.go, &Script::OnNavMeshTargetSpotted, ScriptCallbackKind::NAV_TARGET_SPOTTED);
    }

    if (ref.autoChase) {
        if (auto* agent = ref.scene.GetComponent<NavMeshAgentComponent>(ref.eid)) {
            agent->SetTarget(targetGo.GetID(), sensor.chaseRepathInterval);
        }
    }
}

/// @brief 視界外: 見えていた対象は memoryTime の間だけ保持し、切れたら見失った扱いにする。
void OnTargetNotSeen(const SensorRef& ref, float dt)
{
    NavMeshSensorComponent& sensor = ref.sensor;
    if (!sensor.targetVisible) {
        return;
    }
    if (sensor.memoryTime > 0.0f) {
        // memoryTime 中は検知状態を保持し、タイマーを減算する
        sensor.memoryTimer -= dt;
        // まだ記憶中
        if (sensor.memoryTimer > 0.0f) {
            return;
        }
    }
    // 記憶時間切れ (または memoryTime==0): 検知状態をクリア
    ForgetTarget(ref);
}

} // namespace

ComponentAccess NavMeshSensorSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<NavMeshSensorComponent>()
        .Writes<NavMeshSensorComponent, NavMeshAgentComponent>();
}

void NavMeshSensorSystem::Update(SystemContext& ctx)
{
    Scene& scene = ctx.scene;
    const physics::World* world = &ctx.world;
    const float dt = ctx.dt;
    // 検知 callback の Prefab 生成で同型 Component が増えても、開始時の対象を一度ずつ処理する。
    const auto sensorSpan = scene.GetEntities<NavMeshSensorComponent>();
    const std::vector<EntityID> sensorEntities(sensorSpan.begin(), sensorSpan.end());
    for (EntityID eid : sensorEntities) {
        auto* sensor = scene.GetComponent<NavMeshSensorComponent>(eid);
        auto* go     = scene.GetGameObject(eid);
        if (!sensor || !go || !go->activeInHierarchy() || !sensor->enabled) {
            continue;
        }

        // Behavior Tree との共存
        // BT がある GO では autoChase を無視し、判断は BT に一本化する (両方が agent を
        // 掴むと追跡先が振動する)。検知情報 (targetVisible 等) は BT の有無に関わらず更新する。
        const auto* behaviorTree = scene.GetComponent<BehaviorTreeComponent>(eid);
        const bool btOwnsAgent = behaviorTree != nullptr
                              && behaviorTree->enabled
                              && behaviorTree->runtime != nullptr;
        const SensorRef ref{scene, eid, *go, *sensor, sensor->autoChase && !btOwnsAgent};

        if (SkipScanThisFrame(ref, dt)) {
            continue;
        }

        // 検知判定
        GameObject* targetGo = FindTargetByTag(scene, sensor->targetTag);
        const bool detected = targetGo && IsTargetDetected(*sensor, *go, *targetGo, world);

        // 状態遷移
        const bool wasVisible = sensor->targetVisible;
        if (detected) {
            OnTargetSeen(ref, *targetGo, wasVisible);
        } else {
            OnTargetNotSeen(ref, dt);
        }
    }
}

} // namespace fbzz::scene
