/// @file    BehaviorTreeSystem.cpp
/// @brief   木のロード・共有・評価と、Scene に触るアクションの実装。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#include "Engine/Scene/Systems/AI/BehaviorTreeSystem.hpp"

#include "Engine/Core/Scheduler/SystemContext.hpp"
#include <Core/Logger/Logger.hpp>
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/GameObject.hpp"
#include "Engine/Scene/Scripting/ScriptComponent.hpp"
#include "Engine/Scene/Components/Animation/AnimatorComponent.hpp"
#include "Engine/Scene/Components/Audio/AudioSourceComponent.hpp"
#include "Engine/Scene/Components/AI/BehaviorTreeComponent.hpp"
#include "Engine/Scene/Components/Camera/CameraComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp"
#include "Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp"
#include "Engine/Scene/Systems/Navigation/NavMeshSensorSystem.hpp"
#include "Engine/Scene/Systems/Navigation/NavMeshPatrolSystem.hpp"

#include <Engine/AI/BehaviorTreeAsset.hpp>
#include <Physics/World/World.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>

namespace fbzz::scene {

namespace {

constexpr float kPi = 3.14159265358979323846f;

/// @name 木の共有キャッシュ
/// @note パス → コンパイル済みランタイム。weak_ptr で持ち、誰も参照しなくなれば解放する。
/// @note 構造は個体間で共有し、実行状態だけを個体が持つ。同じ木を使う多数の個体が
/// @note それぞれ複製を持つ無駄を避けるため。
std::unordered_map<std::string, std::weak_ptr<const ai::BehaviorTreeRuntime>>& TreeCache()
{
    static std::unordered_map<std::string, std::weak_ptr<const ai::BehaviorTreeRuntime>> cache;
    return cache;
}

std::shared_ptr<const ai::BehaviorTreeRuntime> AcquireTree(const std::string& path)
{
    if (path.empty()) {
        return nullptr;
    }

    auto& cache = TreeCache();
    if (const auto it = cache.find(path); it != cache.end()) {
        if (auto existing = it->second.lock()) {
            return existing;
        }
    }

    ai::BehaviorTreeAsset asset;
    std::string error;
    if (!ai::LoadBehaviorTreeAsset(path, asset, &error)) {
        FBZZ_LOG_WARN("BehaviorTree: cannot load %s (%s)", path.c_str(), error.c_str());
        return nullptr;
    }

    auto runtime = std::make_shared<ai::BehaviorTreeRuntime>();
    if (!ai::CompileBehaviorTree(asset, *runtime, &error)) {
        FBZZ_LOG_ERROR("BehaviorTree: failed to compile %s (%s)", path.c_str(), error.c_str());
        return nullptr;
    }
    runtime->sourcePath = path;

    for (const std::string& warning : runtime->compileWarnings)
        FBZZ_LOG_WARN("BehaviorTree [%s]: %s", path.c_str(), warning.c_str());

    cache[path] = runtime;
    return runtime;
}

/// @name Scene に触るアクションの実装
class SceneActionHandler final : public ai::IBTActionHandler {
public:
    SceneActionHandler(Scene& scene, physics::World& world) : m_scene(scene), m_world(world) {}

    ai::BTStatus Execute(const ai::BehaviorTreeRuntime& tree, std::uint16_t node,
                         ai::BTInstanceState& state, ai::Blackboard& blackboard,
                         ai::BTTickContext& ctx) override
    {
        GameObject* self = m_scene.GetGameObject(ctx.self);
        if (!self) {
            return ai::BTStatus::Failure;
        }

        const ai::BTNodeParams& params = tree.params[tree.nodes[node].paramIndex];

        switch (tree.nodes[node].type) {
        case ai::BTNodeType::MoveTo:
            return ExecuteMoveTo(params, *self, ctx, blackboard, state, node);
        case ai::BTNodeType::Patrol:
            return ExecutePatrol(*self, ctx);
        case ai::BTNodeType::LookAt:
            return ExecuteLookAt(params, *self, ctx, blackboard);
        case ai::BTNodeType::PlayAnimation:
            return ExecutePlayAnimation(params, *self, ctx);
        case ai::BTNodeType::PlayAudio:
            return ExecutePlaySound(params, *self, ctx);

        // 段階 7 で FBZZ_BT_ACTION + ScriptCodeGen により実装する。Success を返すと
        // 未実装の枝が黙って通過するため Failure を返す。
        case ai::BTNodeType::RunScript:
            return ai::BTStatus::Failure;

        default:
            return ai::BTStatus::Failure;
        }
    }

    void Abort(const ai::BehaviorTreeRuntime& tree, std::uint16_t node,
               ai::BTInstanceState& state, ai::BTTickContext& ctx) override
    {
        (void)state;
        GameObject* self = m_scene.GetGameObject(ctx.self);
        if (!self) {
            return;
        }

        const ai::BTNodeParams& params = tree.params[tree.nodes[node].paramIndex];

        // Running 中に中断されたリーフの後始末。MoveTo を放置すると agent が
        // 古い目的地へ走り続け、割り込んだ行動と競合する。
        switch (tree.nodes[node].type) {
        case ai::BTNodeType::MoveTo: {
            if (auto* agent = m_scene.GetComponent<NavMeshAgentComponent>(ctx.self)) {
                if (params.chaseEntity) {
                    agent->ClearTarget();
                }
                agent->Stop();
            }
            break;
        }
        // Patrol は currentIndex を保持したままにする (復帰時に続きから巡回する)。
        case ai::BTNodeType::Patrol:
            if (auto* bt = m_scene.GetComponent<BehaviorTreeComponent>(ctx.self)) {
                bt->patrolRequested = false;
            }
            if (auto* patrol = m_scene.GetComponent<NavMeshPatrolComponent>(ctx.self)) {
                patrol->started = false;
            }
            if (auto* agent = m_scene.GetComponent<NavMeshAgentComponent>(ctx.self)) {
                agent->Stop();
            }
            break;
        default:
            break;
        }
    }

    bool EvaluateCondition(const ai::BehaviorTreeRuntime& tree, std::uint16_t node,
                           const ai::Blackboard& blackboard,
                           const ai::BTTickContext& ctx) const override
    {
        const ai::BTNodeParams& params = tree.params[tree.nodes[node].paramIndex];

        switch (tree.nodes[node].type) {
        case ai::BTNodeType::HasTarget: {
            bool hasTarget = false;
            return blackboard.GetBool(ai::bb::HasTarget, hasTarget) && hasTarget;
        }

        case ai::BTNodeType::IsTargetInRange: {
            GameObject* self = m_scene.GetGameObject(ctx.self);
            if (!self) {
                return false;
            }
            math::Vector3 targetPos = math::Vector3::ZERO;
            if (!blackboard.GetVector3(ai::bb::TargetPosition, targetPos)) {
                return false;
            }
            bool hasTarget = false;
            if (!blackboard.GetBool(ai::bb::HasTarget, hasTarget) || !hasTarget) {
                return false;
            }

            const float distance = (targetPos - self->transform.worldPosition).Length();
            return distance <= params.range;
        }

        case ai::BTNodeType::IsHealthBelow: {
            float health = 1.0f;
            if (!blackboard.GetFloat(ai::bb::Health01, health)) {
                return false;
            }
            return health < params.threshold01;
        }

        case ai::BTNodeType::HasLineOfSight: {
            GameObject* self = m_scene.GetGameObject(ctx.self);
            if (!self) {
                return false;
            }
            math::Vector3 targetPos = math::Vector3::ZERO;
            if (!blackboard.GetVector3(ai::bb::TargetPosition, targetPos)) {
                return false;
            }

            const math::Vector3 origin = self->transform.worldPosition + math::Vector3::UP * 0.5f;
            math::Vector3 toTarget = targetPos - origin;
            const float distance = toTarget.Length();
            if (distance < 0.0001f) {
                return true;
            }

            const math::Vector3 direction = toTarget * (1.0f / distance);
            physics::RaycastHit hit;
            if (!m_world.Query().Raycast(origin, direction, distance, hit)) {
                return true;
            }
            // 遮蔽物までの距離がターゲットとほぼ同じなら、遮っているのはターゲット自身。
            return hit.distance >= distance - 0.1f;
        }

        default:
            return false;
        }
    }

private:
    ai::BTStatus ExecuteMoveTo(const ai::BTNodeParams& params, GameObject& self,
                               ai::BTTickContext& ctx, ai::Blackboard& blackboard,
                               ai::BTInstanceState& state, std::uint16_t node)
    {
        auto* agent = m_scene.GetComponent<NavMeshAgentComponent>(ctx.self);
        if (!agent) {
            return ai::BTStatus::Failure;
        }

        // 追跡モード: Entity キーの対象を SetTarget で追い続ける。
        if (params.chaseEntity) {
            EntityID target = EntityID::INVALID;
            if (params.moveKey == ai::kInvalidBlackboardKey
                || !blackboard.GetEntity(params.moveKey, target) || !target.IsValid()) {
                return ai::BTStatus::Failure;
            }

            GameObject* targetGo = m_scene.GetGameObject(target);
            if (!targetGo) {
                return ai::BTStatus::Failure;
            }

            // 同じ参照は維持する。SetTarget は再パス用タイマーを戻すため毎 tick 呼ばない。
            GameObject* assignedTarget = agent->target.IsAssigned()
                ? agent->target.Resolve(m_scene) : nullptr;
            if (assignedTarget != targetGo) {
                agent->SetTarget(target, params.repathInterval);
            }

            const float distance =
                (targetGo->transform.worldPosition - self.transform.worldPosition).Length();
            if (distance <= params.acceptanceRadius) {
                return ai::BTStatus::Success;
            }

            // 経路が見つからない状態が続いたら諦める。
            if (agent->isStuck) {
                return ai::BTStatus::Failure;
            }
            return ai::BTStatus::Running;
        }

        // 座標モード: Vector3 キー (無ければ定数) の位置へ 1 度だけ向かう。
        math::Vector3 destination = params.valueVector3;
        if (params.moveKey != ai::kInvalidBlackboardKey) {
            if (!blackboard.GetVector3(params.moveKey, destination)) {
                return ai::BTStatus::Failure;
            }
        }

        // 初回入場時にだけ SetDestination する。
        if (!(state.flags[node] & ai::BTNodeFlag::Entered)) {
            state.flags[node] |= ai::BTNodeFlag::Entered;
            agent->SetDestination(destination);
            return ai::BTStatus::Running;
        }

        const float distance = (destination - self.transform.worldPosition).Length();
        if (distance <= params.acceptanceRadius
            || (agent->destinationReached && !agent->hasDestination)) {
            state.flags[node] &= static_cast<std::uint8_t>(~ai::BTNodeFlag::Entered);
            return ai::BTStatus::Success;
        }
        if (agent->isStuck) {
            state.flags[node] &= static_cast<std::uint8_t>(~ai::BTNodeFlag::Entered);
            return ai::BTStatus::Failure;
        }
        return ai::BTStatus::Running;
    }

    ai::BTStatus ExecutePatrol(GameObject& self, ai::BTTickContext& ctx)
    {
        (void)self;
        auto* patrol = m_scene.GetComponent<NavMeshPatrolComponent>(ctx.self);
        auto* agent  = m_scene.GetComponent<NavMeshAgentComponent>(ctx.self);
        const bool hasPoints = patrol && DescribeControlPointSource(*patrol).HasPoints();
        if (!patrol || !agent || !hasPoints) {
            return ai::BTStatus::Failure;
        }
        if (auto* bt = m_scene.GetComponent<BehaviorTreeComponent>(ctx.self)) {
            bt->patrolRequested = true;
        }

        // 実際の巡回進行は NavMeshPatrolSystem が行う (唯一の実装)。この関数は
        // Running を返して巡回継続の意思を示すだけ。NavMeshPatrolSystem は
        // agent target が設定済みなら巡回を止めるため、先に解除しておく。
        if (agent->target.IsAssigned()) {
            agent->ClearTarget();
        }

        // 巡回は明示的に終わらない。中断されるまで Running。
        return ai::BTStatus::Running;
    }

    ai::BTStatus ExecuteLookAt(const ai::BTNodeParams& params, GameObject& self,
                               ai::BTTickContext& ctx, ai::Blackboard& blackboard)
    {
        math::Vector3 targetPos = params.valueVector3;
        if (params.moveKey != ai::kInvalidBlackboardKey) {
            if (!blackboard.GetVector3(params.moveKey, targetPos)) {
                return ai::BTStatus::Failure;
            }
        } else if (params.key != ai::kInvalidBlackboardKey) {
            if (!blackboard.GetVector3(params.key, targetPos)) {
                return ai::BTStatus::Failure;
            }
        }

        math::Vector3 toTarget = targetPos - self.transform.worldPosition;
        toTarget.y = 0.0f;
        const float distance = toTarget.Length();
        if (distance < 0.0001f) {
            return ai::BTStatus::Success;
        }

        const math::Vector3 desired = toTarget * (1.0f / distance);
        math::Vector3 forward = self.transform.forward;
        forward.y = 0.0f;
        if (forward.LengthSq() < 0.0001f) {
            return ai::BTStatus::Success;
        }
        forward = forward.Normalized();

        const float dot = std::clamp(math::Vector3::Dot(forward, desired), -1.0f, 1.0f);
        const float angleDeg = std::acos(dot) * (180.0f / kPi);

        // 3 度以内なら向き終わったとみなす。完全一致を待つと浮動小数誤差で
        // 永久に Running になる。
        if (angleDeg <= 3.0f) {
            return ai::BTStatus::Success;
        }

        const float step = std::min(params.turnSpeedDeg * ctx.dt, angleDeg);
        const float t = angleDeg > 0.0001f ? step / angleDeg : 1.0f;

        const math::Quaternion target = math::Quaternion::LookRotation(desired, math::Vector3::UP);
        self.transform.rotation = math::Quaternion::Slerp(self.transform.rotation, target, t);
        return ai::BTStatus::Running;
    }

    ai::BTStatus ExecutePlayAnimation(const ai::BTNodeParams& params, GameObject& self,
                                      ai::BTTickContext& ctx)
    {
        (void)self;
        auto* animator = m_scene.GetComponent<AnimatorComponent>(ctx.self);
        if (!animator || params.text.empty()) {
            return ai::BTStatus::Failure;
        }

        animator->SetTrigger(params.text);
        // waitForAnimation は段階 3 では未対応 (Animator の再生完了通知が要る)。
        // 現状はトリガーを立てた時点で Success。
        return ai::BTStatus::Success;
    }

    ai::BTStatus ExecutePlaySound(const ai::BTNodeParams& params, GameObject& self,
                                  ai::BTTickContext& ctx)
    {
        (void)self;
        auto* source = m_scene.GetComponent<AudioSourceComponent>(ctx.self);
        if (!source || params.text.empty()) {
            return ai::BTStatus::Failure;
        }

        if (source->m_pendingOneShots.size() >= AudioSourceComponent::MAX_PENDING_ONE_SHOTS) {
            return ai::BTStatus::Failure;
        }

        AudioSourceComponent::OneShotRequest request;
        request.path        = params.text;
        // ノードの volume は今まで参照されていなかった。one-shot が倍率を持てるようになったので繋ぐ。
        request.volumeScale = params.volume < 0.0f ? 0.0f : params.volume;
        source->m_pendingOneShots.push_back(std::move(request));
        return ai::BTStatus::Success;
    }

    Scene&          m_scene;
    physics::World& m_world;
};

/// @brief 知覚結果を予約キーへ書き込む。
/// @note 段階 3 では NavMeshSensorComponent を情報源にする。
/// @note PerceptionComponent が追加されたら、そちらを優先する。
void PopulateReservedKeys(Scene& scene, EntityID eid, GameObject& self,
                          BehaviorTreeComponent& bt)
{
    ai::Blackboard& blackboard = bt.blackboard;

    blackboard.SetEntity(ai::bb::Self, eid);

    // HomePosition は最初の 1 回だけ記録する (帰還先)。
    if (!blackboard.IsSet(ai::bb::HomePosition)) {
        blackboard.SetVector3(ai::bb::HomePosition, self.transform.worldPosition);
    }

    const auto* sensor = scene.GetComponent<NavMeshSensorComponent>(eid);
    if (!sensor) {
        return;
    }

    blackboard.SetBool(ai::bb::HasTarget, sensor->targetVisible);

    if (sensor->targetVisible && sensor->detectedTarget.IsValid()) {
        blackboard.SetEntity(ai::bb::TargetEntity, sensor->detectedTarget);
        if (GameObject* target = scene.GetGameObject(sensor->detectedTarget)) {
            blackboard.SetVector3(ai::bb::TargetPosition, target->transform.worldPosition);
        }
    }

    // 最後に見た位置は見失った後も残す (捜索行動が使う)。
    blackboard.SetVector3(ai::bb::LastKnownPosition, sensor->lastKnownTargetPos);
}

} // namespace

ComponentAccess BehaviorTreeSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<NavMeshSensorComponent, CameraComponent>()
        .Writes<BehaviorTreeComponent, NavMeshAgentComponent, NavMeshPatrolComponent,
                AnimatorComponent, AudioSourceComponent, Transform>();
}

OrderingHints BehaviorTreeSystem::GetOrder() const
{
    // Sensor の結果を読み、Patrol より先に agent を掴む。
    return OrderingHints{}
        .After<NavMeshSensorSystem>()
        .Before<NavMeshPatrolSystem>();
}

namespace {

/// @brief 実行中の行動木を中断し、巡回の要求と直近の結果を初期化する。
/// @note 無効化・再読み込み・再起動・停止の前に呼ぶ。
/// @param[in]     scene   対象の Scene
/// @param[in]     world   物理ワールド
/// @param[in]     actions アクション実行器
/// @param[in]     eid     対象の個体
/// @param[in,out] bt      中断する行動木コンポーネント
void AbortEntityTree(Scene& scene, physics::World& world, SceneActionHandler& actions,
                     EntityID eid, BehaviorTreeComponent& bt)
{
    bt.patrolRequested = false;
    if (!bt.runtime) {
        return;
    }
    ai::BTTickContext abortCtx;
    abortCtx.scene = &scene;
    abortCtx.world = &world;
    abortCtx.self = eid;
    abortCtx.actions = &actions;
    ai::AbortBehaviorTree(*bt.runtime, bt.state, abortCtx);
    bt.lastRootStatus = ai::BTStatus::Failure;
    std::fill(bt.lastNodeStatus.begin(), bt.lastNodeStatus.end(), static_cast<std::uint8_t>(0));
}

/// @brief 評価の間隔を決める。全カメラから遠い個体は farTickRate まで頻度を落とす。
/// @note カメラの位置は 1 フレームに 1 度だけ集める。
/// @param[in]     scene            対象の Scene
/// @param[in]     bt               行動木コンポーネント
/// @param[in]     go               個体の GameObject
/// @param[in,out] cameraPositions  カメラ位置の一時バッファー
/// @param[in,out] collectedCameras このフレームで集め済みか
/// @return 評価の間隔 (秒)
float ResolveTickRate(Scene& scene, const BehaviorTreeComponent& bt, const GameObject& go,
                      std::vector<math::Vector3>& cameraPositions, bool& collectedCameras)
{
    const float tickRate = bt.tickRate;
    if (!(std::isfinite(bt.farTickDistance) && bt.farTickDistance > 0.0f
          && std::isfinite(bt.farTickRate) && bt.farTickRate > tickRate)) {
        return tickRate;
    }
    if (!collectedCameras) {
        cameraPositions.clear();
        for (EntityID cameraID : scene.GetEntities<CameraComponent>()) {
            const auto* camera = scene.GetComponent<CameraComponent>(cameraID);
            const auto* owner = scene.GetGameObject(cameraID);
            if (camera && camera->enabled && owner && owner->activeInHierarchy()) {
                cameraPositions.push_back(owner->transform.worldPosition);
            }
        }
        collectedCameras = true;
    }
    const float farDistanceSquared = bt.farTickDistance * bt.farTickDistance;
    const auto isFar = [&](const math::Vector3& cameraPosition) {
        return (cameraPosition - go.transform.worldPosition).LengthSq() > farDistanceSquared;
    };
    if (!cameraPositions.empty() && std::all_of(cameraPositions.begin(), cameraPositions.end(), isFar)) {
        return bt.farTickRate;
    }
    return tickRate;
}

/// @brief 木を (再) ロードして実行状態を初期化する。
/// @param[in,out] bt       行動木コンポーネント
/// @param[in]     eid      対象の個体 (RNG の種と評価位相の分散に使う)
/// @param[in]     tickRate 評価の間隔 (秒)
void ReloadTree(BehaviorTreeComponent& bt, EntityID eid, float tickRate)
{
    if (bt.reloadRequested) {
        TreeCache().erase(bt.treePath);
    }
    bt.runtime         = AcquireTree(bt.treePath);
    bt.loadedTreePath  = bt.treePath;
    bt.initialized     = true;
    bt.reloadRequested = false;
    bt.tickCount       = 0;
    bt.elapsedTime     = 0.0f;
    bt.tickElapsed     = 0.0f;

    if (!bt.runtime) {
        bt.state.Clear();
        bt.lastNodeStatus.clear();
        return;
    }
    bt.state.Resize(bt.runtime->NodeCount());
    bt.blackboard.Reset(bt.runtime->blackboard);
    bt.evaluatedRevision = bt.blackboard.GetRevision();
    bt.lastNodeStatus.assign(bt.runtime->NodeCount(), 0);

    // 個体ごとに RNG の種を変える (同じ木でも選択がばらける)。
    bt.state.rngState = 0x9E3779B9u ^ (eid.index * 2654435761u);

    // 評価位相の分散。黄金比の小数部 (低食い違い列) を使う。
    // index % N は連番スポーンで同じ剰余に落ち、同一フレームに集中するため。
    const float phase = std::fmod(static_cast<float>(eid.index) * 0.6180339887f, 1.0f);
    bt.tickTimer = tickRate * phase;
}

/// @brief 間引き中でも評価を起こす理由があるかを調べる。
/// @note 要求・センサーの検知対象の変化・Blackboard の更新のいずれかで起こす。
bool ShouldWake(Scene& scene, EntityID eid, const BehaviorTreeComponent& bt)
{
    bool sensorWake = false;
    if (const auto* sensor = scene.GetComponent<NavMeshSensorComponent>(eid)) {
        bool hadTarget = false;
        EntityID previousTarget = EntityID::INVALID;
        (void)bt.blackboard.GetBool(ai::bb::HasTarget, hadTarget);
        (void)bt.blackboard.GetEntity(ai::bb::TargetEntity, previousTarget);
        sensorWake = hadTarget != sensor->targetVisible
            || (sensor->targetVisible && sensor->detectedTarget != previousTarget);
    }
    return bt.evaluationRequested || sensorWake
        || bt.blackboard.GetRevision() != bt.evaluatedRevision;
}

/// @brief tickRate による間引きを行う。
/// @return 今回は評価せず次のフレームへ送るなら true
bool ThrottleTick(BehaviorTreeComponent& bt, float tickRate, float dt, bool wake)
{
    if (tickRate <= 0.0f) {
        return false;
    }
    bt.tickTimer = (std::min)(bt.tickTimer, tickRate) - dt;
    if (bt.tickTimer > 0.0f && !wake) {
        return true;
    }
    // 起床後も通常の期限を維持し、期限超過分は 1 回だけ実行する。
    if (bt.tickTimer <= 0.0f) {
        bt.tickTimer = tickRate;
    }
    return false;
}

} // namespace

void BehaviorTreeSystem::Update(SystemContext& ctx)
{
    Scene& scene = ctx.scene;
    SceneActionHandler actions(scene, ctx.world);
    bool collectedCameras = false;

    for (EntityID eid : scene.GetEntities<BehaviorTreeComponent>()) {
        auto* bt = scene.GetComponent<BehaviorTreeComponent>(eid);
        auto* go = scene.GetGameObject(eid);
        if (!bt || !go) {
            continue;
        }
        const auto abort = [&] { AbortEntityTree(scene, ctx.world, actions, eid, *bt); };
        if (!go->activeInHierarchy() || !bt->enabled) {
            abort();
            bt->tickElapsed = 0;
            continue;
        }

        const float tickRate = ResolveTickRate(scene, *bt, *go, m_cameraPositions, collectedCameras);

        // ロード / 再ロード
        if (!bt->initialized || bt->reloadRequested || bt->loadedTreePath != bt->treePath) {
            abort();
            ReloadTree(*bt, eid, tickRate);
        }

        if (!bt->runtime) {
            continue;
        }
        // 停止指定の個体は中断して評価しない。
        if (bt->startPaused) {
            abort();
            bt->tickElapsed = 0;
            continue;
        }

        if (bt->restartRequested) {
            abort();
            bt->state.Clear();
            bt->restartRequested = false;
            bt->evaluationRequested = true;
        }

        bt->elapsedTime += ctx.dt;
        bt->tickElapsed += ctx.dt;
        if (ThrottleTick(*bt, tickRate, ctx.dt, ShouldWake(scene, eid, *bt))) {
            continue;
        }

        const float tickDt = bt->tickElapsed;
        bt->tickElapsed = 0;
        bt->evaluationRequested = false;
        ++bt->tickCount;

        // 知覚結果を Blackboard へ
        bt->blackboard.SetTick(bt->tickCount);
        bt->blackboard.SetTime(bt->elapsedTime);
        PopulateReservedKeys(scene, eid, *go, *bt);

        // 評価
        ai::BTTickContext tickCtx;
        tickCtx.scene         = &scene;
        tickCtx.world         = &ctx.world;
        tickCtx.self          = eid;
        tickCtx.dt            = tickDt;
        tickCtx.tick          = bt->tickCount;
        tickCtx.actions       = &actions;
        tickCtx.outNodeStatus = &bt->lastNodeStatus;

        bt->lastRootStatus =
            ai::TickBehaviorTree(*bt->runtime, bt->state, bt->blackboard, tickCtx);
        bt->evaluatedRevision = bt->blackboard.GetRevision();
    }
}

} // namespace fbzz::scene
