/// @file    CollisionDiagnosis.cpp
/// @brief   当たらない理由を、物理と同じ規則を同じ順に当てはめて調べる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Engine/Scene/Systems/Physics/CollisionDiagnosis.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Physics/ColliderSync.hpp>
#include <Physics/Collision/BroadPhase/PairFilter.hpp>
#include <Physics/Collision/NarrowPhase/PhysicsSolver.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

namespace fbzz::scene {

namespace {

constexpr std::size_t MAX_PARTS_PER_SIDE = 64; ///< 片側で調べるコライダーの上限。ラグドールを 1 体ずつ選んでも収まる数。

/// 判定に使えるコライダー 1 個。
struct Part {
    GameObject* object = nullptr; ///< コライダーを持つ物。
    physics::ColliderInstance instance; ///< 物理へ登録するときと同じ内容。
    physics::AABB bounds; ///< ワールド座標で形を囲む箱。
};

/// 片側のコライダーを集めた結果。
struct Side {
    std::vector<Part> parts; ///< 判定に使えるコライダー。
    CollisionVerdict obstacle = CollisionVerdict::NO_COLLIDER; ///< parts が空のときの理由。
    GameObject* culprit = nullptr; ///< その理由を持つ物。
};

/// @brief 使えないコライダーを見つけたことを記録する。選んだ物にいちばん近い、最初の 1 つだけを残す。
void RecordObstacle(Side& side, CollisionVerdict obstacle, GameObject& object)
{
    if (side.obstacle == CollisionVerdict::NO_COLLIDER) {
        side.obstacle = obstacle;
        side.culprit = &object;
    }
}

/// @brief 物が持つ型 T のコライダーを、物理へ登録するときと同じ条件で加える。
template<typename T>
void CollectCollider(Scene& scene, GameObject& object, bool simulating, Side& side)
{
    T* component = object.GetComponent<T>();
    if (!component) {
        return;
    }
    if (!object.activeInHierarchy()) {
        RecordObstacle(side, CollisionVerdict::INACTIVE, object);
        return;
    }
    if (!component->enabled) {
        RecordObstacle(side, CollisionVerdict::COLLIDER_DISABLED, object);
        return;
    }

    // 動いている間は物理が形を持っている。書き換えると、計算中の姿勢を描画用の姿勢で上書きしてしまう。
    const bool ready = simulating && component->collider ? true : PrepareCollider(scene, object, *component);
    if (!ready) {
        RecordObstacle(side, CollisionVerdict::SHAPE_NOT_READY, object);
        return;
    }

    GameObject* owner = FindColliderBodyOwner(object, *component);
    physics::RigidBody* body = owner ? owner->GetComponent<RigidBodyComponent>()->rigidBody.get() : nullptr;
    side.parts.push_back({&object,
        {component->collider.get(), body, &component->material, math::Vector3::ZERO, component->isTrigger, object.layer},
        component->collider->GetAABB()});
}

/// @brief 物と、その子のコライダーを集める。
/// @param[in] excluded この物と、その子は含めない。片方がもう片方の親のときに、同じコライダーを両側へ入れないため。
void CollectSide(Scene& scene, GameObject& object, const GameObject& excluded, bool simulating, Side& side)
{
    if (&object == &excluded || side.parts.size() >= MAX_PARTS_PER_SIDE) {
        return;
    }
    CollectCollider<BoxColliderComponent>(scene, object, simulating, side);
    CollectCollider<AabbColliderComponent>(scene, object, simulating, side);
    CollectCollider<SphereColliderComponent>(scene, object, simulating, side);
    CollectCollider<CapsuleColliderComponent>(scene, object, simulating, side);
    CollectCollider<CylinderColliderComponent>(scene, object, simulating, side);
    CollectCollider<ConvexHullColliderComponent>(scene, object, simulating, side);
    CollectCollider<MeshColliderComponent>(scene, object, simulating, side);
    CollectCollider<TerrainColliderComponent>(scene, object, simulating, side);
    for (int index = 0; index < object.GetChildCount(); ++index) {
        if (GameObject* child = object.GetChild(index)) {
            CollectSide(scene, *child, excluded, simulating, side);
        }
    }
}

/// @brief 2 つの箱の間隔。重なっていれば 0。
float BoxGap(const physics::AABB& a, const physics::AABB& b)
{
    const math::Vector3 separation{
        (std::max)({a.min.x - b.max.x, b.min.x - a.max.x, 0.0f}),
        (std::max)({a.min.y - b.max.y, b.min.y - a.max.y, 0.0f}),
        (std::max)({a.min.z - b.max.z, b.min.z - a.max.z, 0.0f})};
    return separation.Length();
}

/// @brief この剛体が、力を受けても位置を変えないか。
bool IsFixed(const physics::ColliderInstance& instance)
{
    return !instance.body || instance.body->IsStatic();
}

/// @brief 位置を見る前に外れる理由。無ければ空。
/// @note 休止しているだけの組は、位置まで調べる。床で止まった物を «判定しない» と答えると、壊れているように読める。
std::optional<CollisionVerdict> BlockedBy(const Part& a, const Part& b, const LayerCollisionMatrix& layers)
{
    const auto layersCollide = [&layers](int layerA, int layerB) { return layers.CanCollide(layerA, layerB); };
    const bool fixed = IsFixed(a.instance) && IsFixed(b.instance);
    switch (physics::FilterCollisionPair(a.instance, b.instance, layersCollide)) {
    case physics::PairFilterResult::LAYERS_IGNORED:
        return CollisionVerdict::LAYERS_IGNORED;
    case physics::PairFilterResult::SAME_BODY:
        return CollisionVerdict::SAME_BODY;
    case physics::PairFilterResult::BOTH_AT_REST:
        if (fixed) {
            return CollisionVerdict::BOTH_FIXED;
        }
        break;
    case physics::PairFilterResult::TEST:
        break;
    }
    if (!physics::PhysicsSolver::HasPairTest(a.instance.collider->GetType(), b.instance.collider->GetType())) {
        return CollisionVerdict::SHAPES_NOT_SUPPORTED;
    }
    return std::nullopt;
}

/// @brief 形の、いちばん薄い方向の厚み [m]。メッシュと地形は面なので 0。
float Thickness(const Part& part)
{
    const physics::ColliderType type = part.instance.collider->GetType();
    if (type == physics::ColliderType::TRIANGLE_MESH || type == physics::ColliderType::HEIGHT_FIELD) {
        return 0.0f;
    }
    const math::Vector3 extents = part.bounds.Extents();
    return 2.0f * (std::min)({extents.x, extents.y, extents.z});
}

/// @brief 1 回の計算で互いの厚みより大きく動き、触れる瞬間を飛ばすなら、その距離 [m]。恐れが無ければ 0。
float TunnelingTravel(const Part& a, const Part& b, float stepSeconds)
{
    const auto velocity = [](const Part& part) {
        return IsFixed(part.instance) ? math::Vector3::ZERO : part.instance.body->GetVelocity();
    };
    const auto swept = [](const Part& part) { return !IsFixed(part.instance) && part.instance.body->m_useCCD; };
    const bool spheres = a.instance.collider->GetType() == physics::ColliderType::SPHERE
        && b.instance.collider->GetType() == physics::ColliderType::SPHERE;
    // 動いた跡を調べる計算は、球どうしにだけある。
    if (spheres && (swept(a) || swept(b))) {
        return 0.0f;
    }
    const float travel = (velocity(a) - velocity(b)).Length() * stepSeconds;
    return travel > Thickness(a) + Thickness(b) ? travel : 0.0f;
}

/// @brief コライダー 1 組について理由を調べる。
CollisionDiagnosis DiagnosePair(const Part& a, const Part& b, const CollisionDiagnosisOptions& options)
{
    CollisionDiagnosis result;
    result.objectA = a.object;
    result.objectB = b.object;
    result.shapeA = a.instance.collider->GetType();
    result.shapeB = b.instance.collider->GetType();
    result.hasTrigger = a.instance.isTrigger || b.instance.isTrigger;
    result.gap = BoxGap(a.bounds, b.bounds);
    if (const auto blocked = BlockedBy(a, b, options.layers)) {
        result.verdict = *blocked;
        return result;
    }

    const auto atRest = [](const Part& part) { return IsFixed(part.instance) || part.instance.body->IsSleeping(); };
    result.resting = !result.hasTrigger && atRest(a) && atRest(b);
    result.travelPerStep = TunnelingTravel(a, b, options.stepSeconds);
    if (result.gap > 0.0f) {
        result.verdict = CollisionVerdict::APART;
        return result;
    }

    std::vector<physics::ContactPoint> contacts;
    physics::PhysicsSolver().NarrowPhase({{&a.instance, &b.instance}}, contacts);
    if (contacts.empty()) {
        result.verdict = CollisionVerdict::NEAR_MISS;
        return result;
    }
    for (const physics::ContactPoint& contact : contacts) {
        result.depth = (std::max)(result.depth, contact.depth);
    }
    result.verdict = result.hasTrigger ? CollisionVerdict::OVERLAPPING_TRIGGER : CollisionVerdict::TOUCHING;
    return result;
}

/// @brief 複数の組から答えを選ぶ順。小さいほど優先する。
/// @note 触れている組があればそれが答え。無ければ «近い組» を選び、同じ近さなら、近づけても当たらない組を先に出す。
int AnswerRank(CollisionVerdict verdict)
{
    switch (verdict) {
    case CollisionVerdict::TOUCHING:
        return 0;
    case CollisionVerdict::OVERLAPPING_TRIGGER:
        return 1;
    case CollisionVerdict::APART:
    case CollisionVerdict::NEAR_MISS:
        return 3;
    default:
        return 2;
    }
}

/// @brief candidate の方が、答えとしてふさわしいか。
bool IsBetterAnswer(const CollisionDiagnosis& candidate, const CollisionDiagnosis& current)
{
    const int rank = AnswerRank(candidate.verdict);
    const int currentRank = AnswerRank(current.verdict);
    const bool touches = rank < 2 || currentRank < 2;
    if (touches || candidate.gap == current.gap) {
        return rank < currentRank;
    }
    return candidate.gap < current.gap;
}

/// @brief 片側だけで決まる理由を答えにする。
CollisionDiagnosis BlockedSide(const Side& side, GameObject& selected, GameObject& a, GameObject& b)
{
    CollisionDiagnosis result;
    result.verdict = side.obstacle;
    result.objectA = &a;
    result.objectB = &b;
    result.culprit = side.culprit ? side.culprit : &selected;
    return result;
}

} // namespace

CollisionDiagnosis DiagnoseCollision(Scene& scene, GameObject& a, GameObject& b, const CollisionDiagnosisOptions& options)
{
    Side sideA;
    Side sideB;
    CollectSide(scene, a, b, options.simulating, sideA);
    CollectSide(scene, b, a, options.simulating, sideB);
    if (sideA.parts.empty()) {
        CollisionDiagnosis result = BlockedSide(sideA, a, a, b);
        const bool neither = sideB.parts.empty() && sideA.obstacle == CollisionVerdict::NO_COLLIDER
            && sideB.obstacle == CollisionVerdict::NO_COLLIDER;
        if (neither) {
            result.culprit = nullptr;
        }
        return result;
    }
    if (sideB.parts.empty()) {
        return BlockedSide(sideB, b, a, b);
    }

    CollisionDiagnosis best = DiagnosePair(sideA.parts.front(), sideB.parts.front(), options);
    for (const Part& partA : sideA.parts) {
        for (const Part& partB : sideB.parts) {
            const CollisionDiagnosis candidate = DiagnosePair(partA, partB, options);
            if (IsBetterAnswer(candidate, best)) {
                best = candidate;
            }
        }
    }
    return best;
}

} // namespace fbzz::scene
