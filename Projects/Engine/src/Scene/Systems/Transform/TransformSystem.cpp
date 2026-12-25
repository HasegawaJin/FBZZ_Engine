/// @file    TransformSystem.cpp
/// @brief   親子階層のワールド Transform 更新。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note GameObject の親子関係は循環しないことを前提にする。
#include "Engine/Scene/Systems/Transform/TransformSystem.hpp"
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Components/Physics/RigidBodyComponent.hpp"
#include "Engine/Scene/Scene.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include "Engine/Scene/Systems/Gameplay/GameplayComponentSystems.hpp"
#include <cmath>
#include <vector>
#include "TransformWorklist.hpp"
#include "WorldTransformMath.hpp"

namespace fbzz::scene {

static math::Vector3 ComputeWorldScale(const Transform& local, const Transform* parent)
{
    if (!parent) {
        return local.scale;
    }
    return {
        parent->worldScale.x * local.scale.x,
        parent->worldScale.y * local.scale.y,
        parent->worldScale.z * local.scale.z
    };
}

void UpdateWorldTransform(Transform& transform, const Transform* parent) {
    if (!parent) {
        transform.worldRotation = transform.rotation;
        transform.worldPosition = transform.position;
        transform.worldScale    = transform.scale;
        return;
    }
    auto composed = world_pose_detail::ComposePose(
        world_pose_detail::LoadWorldPose(*parent), world_pose_detail::LoadLocalPose(transform));
    if (math::NearlyZero(composed.rotationLength)) {
        // 長さがほぼ 0 の回転は正規化できない。報告と代わりの値は、Quaternion の契約に任せる。
        const math::Quaternion fallback = (parent->worldRotation * transform.rotation).Normalized();
        composed.world.rotation = math::simd::Load4(&fallback.x);
    }
    world_pose_detail::StoreWorldPose(composed.world, transform);
}

namespace {

/// @note 同期中に callback は呼ばない。スレッドごとに容量だけを再利用し、呼び出し後に非所有参照を残さない。
struct TransformTraversalWorkspace {
    std::vector<GameObject*> pending;
    std::vector<GameObject*> ancestors;
    std::vector<const RigidBodyComponent*> interpolatedBodies; ///< Entity の添字から引く、描画用に補間する剛体。
    transform_detail::Worklist sceneWorklist;
};

thread_local TransformTraversalWorkspace s_transformTraversal;
}

static void AppendChildren(GameObject& object, std::vector<GameObject*>& pending)
{
    const int count = object.GetChildCount();
    for (int index = 0; index < count; ++index) {
        if (auto* child = object.GetChild(index)) {
            pending.push_back(child);
        }
    }
}

static void UpdateWorldTransformQueue(std::vector<GameObject*>& pending)
{
    for (size_t index = 0; index < pending.size(); ++index) {
        auto& object = *pending[index];
        // 起点の値コピーや破棄中の操作で、子一覧のリンクとシーン内の親が一致しない場合がある。
        const auto* parent = object.GetParent();
        UpdateWorldTransform(object.transform, parent ? &parent->transform : nullptr);
        AppendChildren(object, pending);
    }
    pending.clear();
}

template<typename Update>
static void CollectAndPropagateScene(Scene& scene, const char* collectMarker, const char* propagateMarker, Update update)
{
    auto& worklist = s_transformTraversal.sceneWorklist;
    {
        const profiler::ProfileScope profile{profiler::ProfilerMarker(collectMarker)};
        worklist.Collect(scene);
    }
    {
        const profiler::ProfileScope profile{profiler::ProfilerMarker(propagateMarker)};
        worklist.Propagate(update);
    }
}

/// @brief 剛体の前回と今回の姿勢の間を、描画用のワールド姿勢にする。
/// @param[in,out] pose 書き込む姿勢。ローカルの値は変えない。
/// @param[in] parent 親の姿勢。ルートなら nullptr。
/// @param[in] body 姿勢の履歴を持つ剛体。
/// @param[in] alpha 前回から今回への割合 (0〜1)。
static void InterpolateWorldTransform(Transform& pose, const Transform* parent, const RigidBodyComponent& body, float alpha)
{
    // 物理履歴はワールド座標なので位置と回転は直接補間し、子がこの描画用の姿勢を親として読む。
    const float inverseAlpha = 1.0f - alpha;
    pose.worldPosition = body.previousPhysicsPosition * inverseAlpha + body.lastPhysicsPosition * alpha;
    pose.worldRotation = math::Quaternion::Slerp(
        body.previousPhysicsRotation, body.lastPhysicsRotation, alpha).Normalized();
    pose.worldScale = ComputeWorldScale(pose, parent);
}

/// @brief 描画用に補間する剛体を、個体から引けるように集める。
/// @param[in] scene 集める Scene。
/// @param[out] bodies Entity の添字ごとの剛体。補間しない個体は null。1 つもなければ空。
/// @note 剛体を持つ個体はシーンの一部だけなので、全個体で 1 個ずつコンポーネントを探すより速い。
static void CollectInterpolatedBodies(const Scene& scene, std::vector<const RigidBodyComponent*>& bodies)
{
    bodies.clear();
    scene.ForEachComponentChunk<RigidBodyComponent>([&](auto ids, auto components) {
        for (std::size_t index = 0; index < ids.size(); ++index) {
            const RigidBodyComponent& body = components[index];
            if (!body.enabled || !body.rigidBody || body.rigidBody->IsStatic() || !body.hasPhysicsPoseHistory) {
                continue;
            }
            if (bodies.empty()) {
                bodies.assign(scene.EntitySlotCount(), nullptr);
            }
            bodies[ids[index].index] = &body;
        }
    });
}

static void ApplyPhysicsInterpolation(Scene& scene, float alpha)
{
    FBZZ_PROFILE_SCOPE("Transform::InterpolateScene");
    constexpr const char* COLLECT_MARKER = "Transform::CollectInterpolationRoots";
    constexpr const char* PROPAGATE_MARKER = "Transform::PropagateInterpolation";
    auto& bodies = s_transformTraversal.interpolatedBodies;
    CollectInterpolatedBodies(scene, bodies);
    if (bodies.empty()) {
        CollectAndPropagateScene(scene, COLLECT_MARKER, PROPAGATE_MARKER, [](GameObject& object, const Transform* parent) {
            UpdateWorldTransform(object.transform, parent);
        });
        return;
    }
    // 物理の確定姿勢を変更しないため、描画補間は world だけへ適用する。
    CollectAndPropagateScene(scene, COLLECT_MARKER, PROPAGATE_MARKER, [&bodies, alpha](GameObject& object, const Transform* parent) {
        if (const RigidBodyComponent* const body = bodies[object.GetID().index]) {
            InterpolateWorldTransform(object.transform, parent, *body, alpha);
        } else {
            UpdateWorldTransform(object.transform, parent);
        }
    });
    // 剛体はこの後で破棄され得る。次の走査まで参照を残さない。
    bodies.clear();
}

ComponentAccess TransformSystem::GetAccess() const
{
    return ComponentAccess{}.Unrestricted();
}

static void InitializePhysicsSyncStates(Scene& scene)
{
    scene.ForEachComponentChunk<RigidBodyComponent>([&scene](auto ids, auto bodies) {
        for (std::size_t index = 0; index < ids.size(); ++index) {
            auto& body = bodies[index];
            if (!body.enabled || !body.rigidBody || body.hasPhysicsSyncState) {
                continue;
            }
            GameObject* object = scene.GetGameObject(ids[index]);
            if (!object) {
                continue;
            }
            const Transform& pose = object->transform;
            body.rigidBody->SetPosition(pose.worldPosition);
            body.rigidBody->SetRotation(pose.worldRotation);
            body.ResetPhysicsSyncState(pose.worldPosition, pose.worldRotation);
        }
    });
}

void TransformSystem::Update(SystemContext& ctx)
{
    Scene& scene = ctx.scene;
    if (ctx.simulating && GetPhase() == Phase::LateUpdate) {
        ApplyPhysicsInterpolation(scene, ctx.interpolationAlpha);
    }
    else {
        FlushWorldTransforms(scene);
    }

    // 同期済みの world で剛体を初期化してから FixedScript に渡す。初回の FixedUpdate が設定した姿勢を初期化で上書きしない。
    if (ctx.simulating && GetPhase() == Phase::PrePhysics) {
        InitializePhysicsSyncStates(scene);
    }
}

void FlushWorldTransforms(Scene& scene)
{
    FBZZ_PROFILE_SCOPE("Transform::FlushScene");
    CollectAndPropagateScene(scene, "Transform::CollectRoots", "Transform::PropagateScene",
        [](GameObject& object, const Transform* parent) {
            UpdateWorldTransform(object.transform, parent);
        });
}

void FlushWorldTransforms(GameObject& root)
{
    FBZZ_PROFILE_SCOPE("Transform::FlushSubtree");
    const auto ancestorsProfile = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("Transform::ResolveAncestors"));
    auto& ancestors = s_transformTraversal.ancestors;
    ancestors.clear();
    for (GameObject* parent = root.GetParent(); parent; parent = parent->GetParent()) {
        ancestors.push_back(parent);
    }
    // 親の world に以前の描画補間値が残り得るため、祖先を上から local で計算し直してから対象を更新する。
    /// @see Docs/design/script-transform-contract.md
    const Transform* parent = nullptr;
    for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it) {
        GameObject& ancestor = **it;
        UpdateWorldTransform(ancestor.transform, parent);
        parent = &ancestor.transform;
    }
    ancestors.clear();
    profiler::Profiler::EndScope(ancestorsProfile);
    FBZZ_PROFILE_SCOPE("Transform::PropagateSubtree");
    UpdateWorldTransform(root.transform, parent);
    if (root.GetChildCount() == 0) {
        return;
    }
    auto& pending = s_transformTraversal.pending;
    pending.clear();
    AppendChildren(root, pending);
    UpdateWorldTransformQueue(pending);
}

void SetWorldPose(Transform& transform, const Transform* parent,
                  const math::Vector3& worldPosition,
                  const math::Quaternion& worldRotation,
                  const math::Vector3& worldScale)
{
    // 親のゼロスケール軸で除算せず、有限なローカル値へ倒す。
    const auto divideSafe = [](const math::Vector3& a, const math::Vector3& b) {
        return math::Vector3{
            std::abs(b.x) > 1e-6f ? a.x / b.x : 0.0f,
            std::abs(b.y) > 1e-6f ? a.y / b.y : 0.0f,
            std::abs(b.z) > 1e-6f ? a.z / b.z : 0.0f
        };
    };

    transform.worldPosition = worldPosition;
    transform.worldRotation = worldRotation.Normalized();
    transform.worldScale    = worldScale;

    if (parent) {
        const Transform& pt = *parent;
        const math::Quaternion inverseParentRotation = pt.worldRotation.Inverse();
        transform.position = divideSafe(
            inverseParentRotation * (worldPosition - pt.worldPosition), pt.worldScale);
        transform.rotation = (inverseParentRotation * worldRotation).Normalized();
        transform.scale    = divideSafe(worldScale, pt.worldScale);
    } else {
        transform.position = worldPosition;
        transform.rotation = worldRotation.Normalized();
        transform.scale    = worldScale;
    }
}

void SetWorldPose(GameObject& go,
                  const math::Vector3& worldPosition,
                  const math::Quaternion& worldRotation,
                  const math::Vector3& worldScale)
{
    const GameObject* parent = go.GetParent();
    SetWorldPose(go.transform, parent ? &parent->transform : nullptr,
        worldPosition, worldRotation, worldScale);
}

}
