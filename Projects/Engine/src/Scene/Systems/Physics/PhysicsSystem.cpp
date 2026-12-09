/// @file    PhysicsSystem.cpp
/// @brief   Scene と physics::World の同期。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @brief RigidBodyComponent と ColliderComponent を physics に反映し、Step 後に Transform へ戻す。
/// @brief Scene から physics への依存方向を保つ。
#include <Engine/Scene/Components/Water/WaterExclusionComponent.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include "Engine/Scene/Systems/Physics/PhysicsSystem.hpp"
#include "../Transform/WorldPoseHelpers.hpp"
#include "Engine/Scene/Systems/Physics/ColliderSync.hpp"
#include "Engine/Scene/Systems/Physics/JointSync.hpp"
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include "Engine/Scene/Components/Physics/CharacterControllerComponent.hpp"
#include "Engine/Scene/Components/Physics/ColliderComponent.hpp"
#include "Engine/Scene/Components/Physics/WheelColliderComponent.hpp"
#include "Engine/Scene/Components/Physics/JointComponent.hpp"
#include "Engine/Scene/Components/Geometry/MeshRenderer.hpp"
#include "Engine/Scene/Components/Physics/RigidBodyComponent.hpp"
#include "Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp"
#include "Engine/Scene/Components/Terrain/TerrainGridComponent.hpp"
#include "Engine/Scene/Components/Physics/VolumeComponent.hpp"
#include "Engine/Scene/Components/Terrain/TerrainComponent.hpp"
#include "Engine/Scene/Components/Water/WaterComponent.hpp"
#include "Engine/Scene/Components/Water/WaterZoneComponent.hpp"
#include "Engine/Scene/Components/Gameplay/TargetPointComponent.hpp"
#include "Engine/Scene/Fields/FlowFieldEval.hpp"
#include "Engine/Scene/Fields/FlowFieldFrame.hpp"
#include "Engine/Scene/Scripting/ScriptComponent.hpp"
#include "Engine/Scene/Systems/Water/WaterSystem.hpp"
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterExclusion.hpp>
#include <Engine/Scene/Water/WaterInteraction.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <Engine/Scene/Water/Surface/WaterDepthField.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Physics/Volumes/ColliderVolume.hpp>
#include <Physics/Collision/Shapes/ConvexHullCollider.hpp>
#include <Physics/Volumes/FlowVolume.hpp>
#include <Physics/Volumes/FluidVolume.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <Physics/World/World.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

using world_pose_detail::WriteWorldPoseToTransform;

namespace {

/// @brief 近い順に車輪を支えるシーン登録済みの剛体を探す。
/// @param[in] wheelObject サスペンションの取付点を持つオブジェクト。
/// @return 固定ステップ中だけ借用できる組み付け先。該当しなければ nullptr。
physics::RigidBody* FindWheelBody(GameObject& wheelObject)
{
    for (GameObject* object = &wheelObject; object; object = object->GetParent()) {
        auto* component = object->GetComponent<RigidBodyComponent>();
        if (component && component->enabled && component->bodyHandle.IsValid()) {
            return component->rigidBody.get();
        }
    }
    return nullptr;
}

/// @brief 剛体の並進と回転を接地点での速度 [m/s] に合成する。
/// @param[in] body 接地点に触れる剛体。静的な形状は nullptr 可。
/// @param[in] point 速度を評価するワールド座標 [m]。
math::Vector3 WheelPointVelocity(const physics::RigidBody* body, const math::Vector3& point)
{
    if (!body) {
        return math::Vector3::ZERO;
    }
    return body->GetVelocity()
        + math::Vector3::Cross(body->GetAngularVelocity(), point - body->GetPosition());
}

struct WheelSuspensionImpulse {
    physics::RigidBody* chassis = nullptr; ///< 支持力を受ける車体。固定ステップ中だけ借用する。
    physics::RigidBody* ground = nullptr; ///< 反力を受ける接地先。静的な形状の場合は nullptr 可。
    math::Vector3 mount; ///< 車体側の作用点のワールド座標 [m]。
    math::Vector3 contact; ///< 路面側の作用点のワールド座標 [m]。
    math::Vector3 impulse; ///< 車体へ適用するワールド空間の力積 [N·s]。
};

/// @brief Scene 同期後の形状へレイを飛ばし、次の固定ステップで使う力積を集めて適用する。
/// @param[in,out] scene 車輪と動的剛体の設定を保持するシーン。
/// @param[in,out] world 同期済みの形状へ照会し、借用した剛体へ力積を加える。
/// @param[in] fixedDt ばね力を力積に換算する固定ステップの長さ [s]。
void ApplyWheelSuspension(Scene& scene, physics::World& world, float fixedDt)
{
    const auto wheelEntities = scene.GetEntities<WheelColliderComponent>();
    if (wheelEntities.empty() || !std::isfinite(fixedDt) || fixedDt <= 0.0f) {
        return;
    }

    // 全輪で同じ時点の剛体速度を使うため、照会中は速度を書き換えない。
    static thread_local std::vector<WheelSuspensionImpulse> pendingImpulses;
    pendingImpulses.clear();
    for (EntityID id : wheelEntities) {
        GameObject* object = scene.GetGameObject(id);
        const auto* wheel = scene.GetComponent<WheelColliderComponent>(id);
        if (!object || !object->activeInHierarchy() || !wheel || !wheel->enabled) {
            continue;
        }
        if (!wheel->simulateSuspension || !wheel->HasValidDimensions() || wheel->suspensionTravel == 0.0f) {
            continue;
        }
        const bool validSpring = std::isfinite(wheel->spring) && wheel->spring >= 0.0f;
        const bool validDamper = std::isfinite(wheel->damper) && wheel->damper >= 0.0f;
        if (!validSpring || !validDamper) {
            continue;
        }

        auto* chassis = FindWheelBody(*object);
        if (!chassis || chassis->IsStatic()) {
            continue;
        }

        // 車体自身とトリガーを無視して、タイヤの接地面までの距離を求める。
        const math::Vector3 mount = object->transform.worldPosition;
        const math::Vector3 suspensionUp = object->transform.worldRotation * math::Vector3::UP;
        const float rayLength = wheel->ContactDistance();
        const auto isRoad = [chassis, wheelLayer = object->layer, &world](const physics::ColliderInstance& candidate) {
            return !candidate.isTrigger && candidate.body != chassis
                && world.LayersCollide(wheelLayer, candidate.layer);
        };
        physics::RaycastHit hit;
        if (!world.Query().Raycast(mount, -suspensionUp, rayLength, hit, isRoad)) {
            continue;
        }
        if (math::Vector3::Dot(hit.normal, suspensionUp) <= 0.0f) {
            continue;
        }

        // 地面を引っ張らないよう、ばねとダンパーを合算した支持力の下限は 0 とする。
        const float compression = std::clamp(rayLength - hit.distance, 0.0f, wheel->suspensionTravel);
        const math::Vector3 relativeVelocity =
            WheelPointVelocity(chassis, mount) - WheelPointVelocity(hit.body, hit.point);
        const float extensionSpeed = math::Vector3::Dot(relativeVelocity, suspensionUp);
        const float force = wheel->spring * compression - wheel->damper * extensionSpeed;
        const float impulse = force * fixedDt;
        if (std::isfinite(impulse) && impulse > 0.0f) {
            pendingImpulses.push_back({chassis, hit.body, mount, hit.point, suspensionUp * impulse});
        }
    }

    // 固定ステップ全体の力積を一度適用し、World のサブステップ数による荷重差を防ぐ。
    for (const WheelSuspensionImpulse& support : pendingImpulses) {
        support.chassis->ApplyImpulseAtPoint(support.impulse, support.mount);
        if (support.ground && !support.ground->IsStatic()) {
            support.ground->ApplyImpulseAtPoint(-support.impulse, support.contact);
        }
    }
    pendingImpulses.clear();
}

struct SpatialDebugRequestState {
    PhysicsSpatialDebugRequest request;
    uint64_t revision = 0;
};

struct SpatialDebugBridge {
    std::atomic<bool> enabled{false};
    std::mutex mutex;
    uint64_t revision = 0;
    std::shared_ptr<const SpatialDebugRequestState> request;
    std::shared_ptr<const PhysicsSpatialDebugSnapshot> snapshot;
};

SpatialDebugBridge& GetSpatialDebugBridge()
{
    static SpatialDebugBridge bridge;
    return bridge;
}

bool SameSpatialDebugRequest(const PhysicsSpatialDebugRequest& a,
                             const PhysicsSpatialDebugRequest& b)
{
    const auto& x = a.physics;
    const auto& y = b.physics;
    return a.sceneGeneration == b.sceneGeneration && a.selectedEntity == b.selectedEntity
        && x.enabled == y.enabled && x.hierarchy == y.hierarchy && x.bounds == y.bounds
        && x.candidatePairs == y.candidatePairs && x.selectedOnly == y.selectedOnly
        && x.minDepth == y.minDepth && x.maxDepth == y.maxDepth
        && x.maxNodes == y.maxNodes && x.maxProxies == y.maxProxies && x.maxPairs == y.maxPairs;
}

std::shared_ptr<const SpatialDebugRequestState> ReadSpatialDebugRequest(uint64_t sceneGeneration)
{
    auto& bridge = GetSpatialDebugBridge();
    if (!bridge.enabled.load(std::memory_order_acquire)) {
        return {};
    }
    std::scoped_lock lock(bridge.mutex);
    return bridge.request && bridge.request->request.sceneGeneration == sceneGeneration
        ? bridge.request : nullptr;
}

void PublishSpatialDebugSnapshot(const std::shared_ptr<const SpatialDebugRequestState>& request,
                                 std::shared_ptr<const physics::BroadPhaseDebugSnapshot> snapshot,
                                 uint64_t worldEpoch)
{
    if (!request || !snapshot || snapshot->worldEpoch != worldEpoch || !snapshot->request.enabled) {
        return;
    }
    auto& bridge = GetSpatialDebugBridge();
    std::scoped_lock lock(bridge.mutex);
    if (bridge.request != request || bridge.revision != request->revision) {
        return;
    }
    bridge.snapshot = std::make_shared<const PhysicsSpatialDebugSnapshot>(
        PhysicsSpatialDebugSnapshot{request->request.sceneGeneration, request->revision, std::move(snapshot)});
}

struct ColliderOwner {
    GameObject* gameObject = nullptr;
    ColliderComponent* collider = nullptr;
};

/// @brief physics::CollisionEvent は Collider* のペアを持つが Scene 側の情報を持たない。
/// @brief このマップで Collider* → (GameObject*, ColliderComponent*) を O(1) で逆引きし、
/// @brief Script へのコールバック発火で使う。
using ColliderOwnerMap = std::unordered_map<const physics::Collider*, ColliderOwner>;

template<typename T>
physics::ColliderHandle SelectedColliderHandle(Scene& scene, EntityID selected, const ColliderOwnerMap& owners)
{
    const T* collider = scene.GetComponent<T>(selected);
    return collider && collider->enabled && collider->collider && owners.contains(collider->collider.get())
        ? collider->colliderHandle : physics::ColliderHandle{};
}

/// @note 同期済みで有効なコンポーネントだけを解決し、呼び出し後はコンポーネントのポインターを保持しない。
/// @note 複数のコライダー型がある場合は PhysicsSystem の同期順で最初の有効なハンドルを使う。
physics::ColliderHandle ResolveSelectedCollider(Scene& scene, EntityID selected, const ColliderOwnerMap& owners)
{
    GameObject* owner = scene.GetGameObject(selected);
    if (!owner || !owner->activeInHierarchy()) {
        return {};
    }
    physics::ColliderHandle handle;
    if ((handle = SelectedColliderHandle<AabbColliderComponent>(scene, selected, owners)).IsValid()) {
        return handle;
    }
    if ((handle = SelectedColliderHandle<BoxColliderComponent>(scene, selected, owners)).IsValid()) {
        return handle;
    }
    if ((handle = SelectedColliderHandle<SphereColliderComponent>(scene, selected, owners)).IsValid()) {
        return handle;
    }
    if ((handle = SelectedColliderHandle<CapsuleColliderComponent>(scene, selected, owners)).IsValid()) {
        return handle;
    }
    if ((handle = SelectedColliderHandle<CylinderColliderComponent>(scene, selected, owners)).IsValid()) {
        return handle;
    }
    if ((handle = SelectedColliderHandle<MeshColliderComponent>(scene, selected, owners)).IsValid()) {
        return handle;
    }
    if ((handle = SelectedColliderHandle<ConvexHullColliderComponent>(scene, selected, owners)).IsValid()) {
        return handle;
    }
    return SelectedColliderHandle<TerrainColliderComponent>(scene, selected, owners);
}

using ScriptCollisionCallback = void (Script::*)(const CollisionInfo&);
/// @brief 剛体ごとのコライダー体積の合計。水の浮力が «体がどれだけ沈んだか» を測るのに使う。
using BodyVolumeMap = physics::BodyVolumeMap;

/// @brief Transform の直接編集は動的剛体に対するテレポート要求として扱う。
/// @brief 浮動小数の再計算誤差では履歴をリセットしないよう、位置と回転に小さい許容値を持たせる。
bool PoseChanged(const RigidBodyComponent& component, const Transform& transform)
{
    if (!component.hasPhysicsSyncState) {
        return true;
    }
    constexpr float POSITION_EPSILON_SQ = 1.0e-10f;
    constexpr float ROTATION_DOT_EPSILON = 1.0e-5f;
    const bool positionChanged =
        (transform.worldPosition - component.lastPhysicsPosition).LengthSq() >
        POSITION_EPSILON_SQ;
    const float rotationDot = std::abs(math::Quaternion::Dot(
        transform.worldRotation.Normalized(), component.lastPhysicsRotation));
    return positionChanged || (1.0f - rotationDot) > ROTATION_DOT_EPSILON;
}

/// @brief 水面 1 面ぶんを physics::FluidVolume の入力へ写す。
/// @note 法則そのものは Physics が持つ (physics::FluidVolume)。ここに残すのは配線だけ。
/// @note 波・境界・流速 callback は同じ水面 snapshot を共有し、物理 substep 中に Scene と編集値を触らない。
/// @note 流速の callback は不変の場を shared_ptr で共有し、全 substep と全水面で同じ配列を読む。
/// @param[in] frameTime フレーム終端の累積秒 (SystemContext::time)。流速と startTime の基準。
/// @see Docs/design/buoyancy.md
/// @see Docs/design/water-waves.md 「流れの場が水面に出る 3 つの道」
physics::FluidVolumeDesc MakeWaterFluidDesc(const WaterComponent& water,
                                            const Transform& transform,
                                            std::shared_ptr<const std::vector<ActiveFlowField>> fields,
                                            std::shared_ptr<const physics::BodyRadiusMap> radii,
                                            float frameTime,
                                            float fixedDt)
{
    physics::FluidVolumeDesc desc;
    const auto snapshot = std::make_shared<const WaterComponent>(water);
    desc.surfaceHeight = [snapshot, pose = transform](float worldX, float worldZ, float time) {
        WaterSurfaceHeightSample sample;
        if (!TrySampleWaterSurfaceHeightWorld(*snapshot, pose, {worldX, pose.worldPosition.y, worldZ}, time, sample,
                WaterSurfaceReadView::SIMULATION)) {
            return 0.0f;
        }
        return sample.displacement;
    };
    if (UsesWaterSurfaceGeometry(water, WaterSurfaceReadView::SIMULATION)
        || (WaterSurfaceUsesHorizon(water, WaterSurfaceReadView::SIMULATION)
            && water.EffectiveDepthField(WaterSurfaceReadView::SIMULATION))) {
        desc.depthLimitAt = [snapshot, pose = transform](float worldX, float worldZ, float time) {
            WaterSurfaceHeightSample sample;
            if (!TrySampleWaterSurfaceHeightWorld(*snapshot, pose,
                    {worldX, pose.worldPosition.y, worldZ}, time, sample,
                    WaterSurfaceReadView::SIMULATION)) {
                return 0.0f;
            }
            return sample.waterDepthLimit;
        };
    }
    desc.containsXZ = [snapshot, pose = transform](float worldX, float worldZ, float time) {
        return WaterSurfaceContainsXZ(*snapshot, pose, worldX, worldZ, time,
            WaterSurfaceReadView::SIMULATION);
    };
    desc.pointAllowed = [snapshot](const math::Vector3& worldPosition) {
        return !IsWaterPointExcluded(WaterSurfaceExclusions(
            *snapshot, WaterSurfaceReadView::SIMULATION), worldPosition);
    };
    desc.allowProbeIntersection = true;
    // Rectangle は .mat の一様な current、Spline は制御点から焼いた速度を基流にし、明示 FlowField を足す。
    // これで浮いた物は flowCoupling を立てなくても Vortex の周りを回る。
    desc.flowVelocity = [snapshot, snapshotFields = fields,
         baseY = transform.worldPosition.y,
         time = frameTime](const math::Vector3& p) {
        return WaterFlowVelocityAt(*snapshot, *snapshotFields, baseY, p, time,
            WaterSurfaceReadView::SIMULATION);
    };
    desc.center     = transform.worldPosition;
    const float displacementBound = water.SurfaceHeightBound(WaterSurfaceReadView::SIMULATION);
    if (WaterSurfaceUsesHorizon(water, WaterSurfaceReadView::SIMULATION)) {
        // Horizon の水平所属を有限 AABB で落とさない。深さと各 probe の除外判定は維持する。
        desc.halfX = std::numeric_limits<float>::infinity();
        desc.halfZ = std::numeric_limits<float>::infinity();
    } else if (!UsesWaterSurfaceGeometry(water, WaterSurfaceReadView::SIMULATION)
        && !IsSplineSurface(WaterSurfaceEffectiveShape(water, WaterSurfaceReadView::SIMULATION))) {
        const auto extentX = transform.worldRotation
            * math::Vector3{water.extentX * 0.5f * transform.worldScale.x, 0.0f, 0.0f};
        const auto extentZ = transform.worldRotation
            * math::Vector3{0.0f, 0.0f, water.extentZ * 0.5f * transform.worldScale.z};
        desc.halfX = std::abs(extentX.x) + std::abs(extentZ.x) + displacementBound;
        desc.halfZ = std::abs(extentX.z) + std::abs(extentZ.z) + displacementBound;
    } else if (const WaterSplineSnapshot* geometry = WaterSurfaceGeometry(water, WaterSurfaceReadView::SIMULATION)) {
        desc.halfX = (std::max)(std::abs(geometry->worldBoundsMin.x - transform.worldPosition.x),
            std::abs(geometry->worldBoundsMax.x - transform.worldPosition.x)) + displacementBound;
        desc.halfZ = (std::max)(std::abs(geometry->worldBoundsMin.z - transform.worldPosition.z),
            std::abs(geometry->worldBoundsMax.z - transform.worldPosition.z)) + displacementBound;
    }
    desc.buoyancy   = water.buoyancy;
    desc.drag       = water.waterDrag;
    desc.depthLimit = water.buoyancyDepth;
    // Time::Tick はフレーム終端時刻を公開済みで、World は各サブステップ前に水域を更新する。
    // 区間の始めからサンプリングし、最後の浮力計算を描画時の波の時刻に合わせる。
    desc.startTime  = frameTime - fixedDt;
    desc.surfaceHeightBound = water.SurfaceHeightBound(WaterSurfaceReadView::SIMULATION);
    desc.radii      = std::move(radii);
    return desc;
}

/// @brief シーンの流れを physics::FlowVolume として 1 個だけ申告する。
/// @return 今フレームのハンドル。場が 1 本も無ければ無効ハンドル (EndSceneSync が枠を返す)。
/// @pre FlowFieldSystem (PrePhysics) がこの System より前に走ること。走らなくても
/// @note Scene::FlowFrame() が遅延更新するが、その場合は収集の時刻がフレーム内でぶれる。
/// @note flowVelocity は不変のスナップショットを共有し、物理ステップ中に Scene を参照しない。
/// @note 場が 1 本も無いフレームは申告しない。無いことは «流速 0» ではなく «媒質について
/// @note 何も言っていない» 意味で、0 を渡すと flowCoupling を立てた体が理由もなく減速する。
/// @param[in] frameTime フレーム終端の累積秒 (SystemContext::time)。場のスクロール時刻として固定する。
/// @see Docs/design/flow-field.md §9-6
physics::VolumeHandle SyncFlowVolume(Scene& scene, physics::World& world,
                                     physics::VolumeHandle handle, float frameTime)
{
    const FlowFieldFrame& frame = scene.FlowFrame();
    if (frame.fields->empty()) {
        return {};
    }

    physics::FlowVolumeDesc desc;
    // channels は全ビット。剛体にはチャンネルの申告が無いので «どの場も受ける»。
    // 時刻を捕まえ時に固定するのは、Curl のスクロールが substep ごとに進むと
    // 同じフレームの中で場が動いてしまうため。
    desc.flowVelocity = MakeFlowSampler(frame, {}, frameTime);
    return world.Registry().SyncVolume(handle, std::make_unique<physics::FlowVolume>(std::move(desc)));
}

/// @brief AddColliderInstance — 構築・姿勢反映済みの Collider を World へ登録する。
/// @brief PRECONDITION: 呼び出し前に PrepareCollider() が成功していること (col.collider が有効)。
template<typename T>
void AddColliderInstance(Scene& scene,
                         GameObject& go,
                         T& col,
                         physics::World& world,
                         ColliderOwnerMap& colliderOwners,
                         BodyVolumeMap& bodyVolumes,
                         float dt)
{
    auto* rb = go.GetComponent<RigidBodyComponent>();
    physics::RigidBody* body = rb && rb->enabled && rb->rigidBody ? rb->rigidBody.get() : nullptr;

    // 祖先の剛体へ属させる指定。自分に剛体が無いときだけ遡る。既定では遡らない —
    // «親が剛体・子は静的な床» の構成もあるため、遡るかはコライダー側の申告に任せ、
    // 立てた所だけが «同じ体の一部» になる。質量も遡らせない。下の FromDensity は
    // «この剛体の体積» を積むので、子の当たり (骨のヒットボックス等) まで数えると
    // 形を 1 つ足すたびに質量が勝手に増える。質量は自分の GameObject の分だけ。
    bool attachedToAncestor = false;
    if (!body && col.attachToParentBody) {
        for (GameObject* parent = go.GetParent(); parent; parent = parent->GetParent()) {
            auto* parentRb = parent->GetComponent<RigidBodyComponent>();
            if (parentRb && parentRb->enabled && parentRb->rigidBody) {
                body = parentRb->rigidBody.get();
                attachedToAncestor = true;
                break;
            }
        }
    }

    // 共有 .physmat を参照しているなら、この時点で実効値へ解決する。毎フレーム解決する
    // のは、エディタで .physmat を編集した結果を参照コライダーへ待ち時間なく反映させる
    // ため。未参照なら即 return、参照ありでも AssetManager のパスキャッシュ引きだけなので
    // フレームコストは実質ゼロ。
    col.ResolvePhysicsMaterial();

    // 密度モードの剛体へ、このコライダーぶんの質量を積む。
    if (rb && rb->massMode == MassMode::FromDensity && col.collider) {
        rb->computedMass += col.collider->ComputeVolume() * col.material.density;
    }

    // 剛体を持つコライダーの姿勢は World::UpdateColliders が
    // «body の位置 + body の回転 × centerOffset» で組む。剛体が自分の GameObject に
    // 乗っているときは body の姿勢 = 自分の姿勢なので、centerOffset はローカルの
    // center そのままでよい。祖先の剛体へ属させたときは両者がずれるので、
    // «body から見た自分» へ直さないと、当たりが親の位置に生えてしまう。
    // ⚠ 回転は body のものが使われる。祖先へ属させてよいのは、向きが剛体と揃っている
    // 当たりだけ (骨と一緒に回る当たりは、この経路では正しく回らない)。
    math::Vector3 centerOffset = ColliderCenterOffset(go, col);
    if (attachedToAncestor && body) {
        centerOffset = body->GetRotation().Inverse()
                     * (ColliderWorldCenter(go, col) - body->GetPosition());
    }
    physics::ColliderInstance instance{ col.collider.get(), body, &col.material, centerOffset, col.isTrigger, go.layer };
    col.colliderHandle = world.Registry().SyncCollider(col.colliderHandle, instance);
    colliderOwners[col.collider.get()] = { &go, &col };
    // トリガーは体の一部ではないので、浸かる大きさには数えない。
    if (body && !col.isTrigger) {
        bodyVolumes[body] += col.collider->ComputeVolume();
    }

    auto* volume = go.GetComponent<VolumeComponent>();
    if (volume && volume->enabled && col.isTrigger) {
        if (volume->duration >= 0.0f && volume->elapsed >= volume->duration) {
            return;
        }
        if (volume->duration >= 0.0f) {
            volume->elapsed += dt;
        }

        physics::VolumeSettings settings;
        settings.type = volume->type;
        settings.gravity = volume->gravity;
        settings.magneticField = volume->magneticField;
        settings.swirlStrength = volume->swirlStrength;
        settings.inwardStrength = volume->inwardStrength;
        settings.liftStrength = volume->liftStrength;
        settings.explosionImpulse = volume->explosionImpulse;
        settings.timeScale = volume->timeScale;
        settings.duration = volume->duration;

        volume->volumeHandle = world.Registry().SyncVolume(
            volume->volumeHandle,
            std::make_unique<physics::ColliderVolume>(col.collider.get(), settings));
    }
}

template<typename T>
void SyncColliderComponents(Scene& scene,
                            physics::World& world,
                            ColliderOwnerMap& colliderOwners,
                            BodyVolumeMap& bodyVolumes,
                            float dt)
{
    // GameObject 全体を毎 fixed step 走査して各 Collider 型を GetComponent すると、
    // 物理を持たないオブジェクト数に比例して固定コストが増える。ComponentArray が
    // 保持する Entity span を入口にし、存在する Collider component だけを同期する。
    for (EntityID id : scene.GetEntities<T>()) {
        GameObject* go = scene.GetGameObject(id);
        T* col = scene.GetComponent<T>(id);
        if (!go || !go->activeInHierarchy() || !col || !col->enabled) {
            continue;
        }

        // 構築 → 形状同期 → 姿勢反映は ColliderSync に集約。
        // 同じ手順をコライダー可視化 (DebugCollidersPass) も使うため、両者の見え方が一致する。
        if (!PrepareCollider(scene, *go, *col)) {
            continue;
        }

        AddColliderInstance(scene, *go, *col, world, colliderOwners, bodyVolumes, dt);
    }
}

/// @brief event の向きは A → B で固定されているため、B 側のスクリプトへ渡すときは
/// @brief 法線と相対速度を反転させて「自分から見た相手」に揃える。
/// @brief approachSpeed / normalImpulse はスカラーで、両者を同時に反転すると
/// @brief 内積の符号が変わらないため、どちら側でも同じ値になる。
CollisionInfo BuildCollisionInfo(const ColliderOwner& self,
                                 const ColliderOwner& other,
                                 const physics::CollisionEvent& event,
                                 bool flipped)
{
    const float sign = flipped ? -1.0f : 1.0f;

    CollisionInfo info;
    info.self = self.gameObject;
    info.other = other.gameObject;
    info.selfCollider = self.collider;
    info.otherCollider = other.collider;
    info.contactNormal = event.normal * sign;
    info.contactPoint = event.point;
    info.contactDepth = event.depth;
    info.relativeVelocity = event.relativeVelocity * sign;
    info.approachSpeed = event.approachSpeed;
    info.impactImpulse = event.normalImpulse;
    return info;
}

/// @brief CharacterController は Script の有無にかかわらず物理接触を受け取る。
/// @note 接地判定のためだけに全キャラクターへ同じ OnCollisionStay 実装を要求すると、
/// @note スクリプトを使わない敵・NPC・プレハブが成立しない。
void RegisterCharacterGroundContact(const ColliderOwner& self,
                                    const ColliderOwner& other,
                                    const physics::CollisionEvent& event,
                                    bool flipped)
{
    if (!self.gameObject || !other.gameObject) {
        return;
    }

    auto* controller = self.gameObject->GetComponent<CharacterControllerComponent>();
    if (!controller) {
        return;
    }

    controller->RegisterGroundContact(BuildCollisionInfo(self, other, event, flipped));
}

GameObject* CollisionRigidBodyOwner(const ColliderOwner& owner)
{
    if (!owner.gameObject) {
        return nullptr;
    }
    auto* body = owner.gameObject->GetComponent<RigidBodyComponent>();
    if (body && body->enabled && body->rigidBody) {
        return owner.gameObject;
    }
    if (!owner.collider || !owner.collider->attachToParentBody) {
        return nullptr;
    }
    for (GameObject* parent = owner.gameObject->GetParent(); parent; parent = parent->GetParent()) {
        body = parent->GetComponent<RigidBodyComponent>();
        if (body && body->enabled && body->rigidBody) {
            return parent;
        }
    }
    return nullptr;
}

/// @note 上向きの検証した固定接触だけを供給し、動体同士の衝突を砂床として扱わない。
void RegisterWaterGroundContact(Scene& scene, const ColliderOwner& self, const ColliderOwner& other,
    const physics::CollisionEvent& event, bool flipped)
{
    GameObject* bodyOwner = CollisionRigidBodyOwner(self);
    if (!bodyOwner) {
        return;
    }
    if (GameObject* otherBodyOwner = CollisionRigidBodyOwner(other)) {
        const auto* body = otherBodyOwner->GetComponent<RigidBodyComponent>();
        if (body && body->rigidBody && !body->rigidBody->IsStatic()) {
            return;
        }
    }
    SupplyWaterGroundContact(scene, bodyOwner->GetID(), event.point,
        event.normal * (flipped ? 1.0f : -1.0f), event.approachSpeed);
}

void DispatchToScript(Scene& scene,
                      const ColliderOwner& self,
                      const ColliderOwner& other,
                      const physics::CollisionEvent& event,
                      bool flipped,
                      ScriptCollisionCallback callback,
                      ScriptCallbackKind kind)
{
    if (!self.gameObject || !other.gameObject) {
        return;
    }

    auto* scriptComponent = self.gameObject->GetComponent<ScriptComponent>();
    if (!scriptComponent) {
        return;
    }

    CollisionInfo info = BuildCollisionInfo(self, other, event, flipped);

    for (auto& entry : scriptComponent->scripts) {
        if (!entry.script || !entry.script->enabled) {
            continue;
        }
        entry.script->SetContext(&scene, self.gameObject);
        entry.script->ExecuteProfiledCallback(callback, info, kind, "collision callback");
    }
}

void DispatchCollisionEvent(Scene& scene,
                            const ColliderOwnerMap& owners,
                            const physics::CollisionEvent& event,
                            ScriptCollisionCallback callback,
                            ScriptCallbackKind kind,
                            bool registerGroundContact)
{
    auto ownerA = owners.find(event.colliderA);
    auto ownerB = owners.find(event.colliderB);
    if (ownerA == owners.end() || ownerB == owners.end()) {
        return;
    }

    if (registerGroundContact && !event.isTrigger) {
        RegisterCharacterGroundContact(ownerA->second, ownerB->second, event, false);
        RegisterCharacterGroundContact(ownerB->second, ownerA->second, event, true);
        RegisterWaterGroundContact(scene, ownerA->second, ownerB->second, event, false);
        RegisterWaterGroundContact(scene, ownerB->second, ownerA->second, event, true);
    }

    DispatchToScript(scene, ownerA->second, ownerB->second, event, false, callback, kind);
    DispatchToScript(scene, ownerB->second, ownerA->second, event, true,  callback, kind);
}

void DispatchCollisionEvents(Scene& scene,
                             physics::World& world,
                             const ColliderOwnerMap& owners)
{
    for (const auto& event : world.GetEnterEvents())
    {
        DispatchCollisionEvent(scene, owners, event, event.isTrigger
            ? &Script::OnTriggerEnter
            : &Script::OnCollisionEnter, event.isTrigger
                ? ScriptCallbackKind::TRIGGER_ENTER
                : ScriptCallbackKind::COLLISION_ENTER, true);
    }

    for (const auto& event : world.GetStayEvents())
    {
        DispatchCollisionEvent(scene, owners, event, event.isTrigger
            ? &Script::OnTriggerStay
            : &Script::OnCollisionStay, event.isTrigger
                ? ScriptCallbackKind::TRIGGER_STAY
                : ScriptCallbackKind::COLLISION_STAY, true);
    }

    for (const auto& event : world.GetExitEvents())
    {
        DispatchCollisionEvent(scene, owners, event, event.isTrigger
            ? &Script::OnTriggerExit
            : &Script::OnCollisionExit, event.isTrigger
                ? ScriptCallbackKind::TRIGGER_EXIT
                : ScriptCallbackKind::COLLISION_EXIT, false);
    }
}

}

uint64_t PhysicsSystem::SetSpatialDebugRequest(const PhysicsSpatialDebugRequest& request)
{
    auto& bridge = GetSpatialDebugBridge();
    std::scoped_lock lock(bridge.mutex);
    if (!request.physics.enabled || request.sceneGeneration == 0) {
        if (bridge.request || bridge.snapshot) {
            ++bridge.revision;
        }
        bridge.request.reset();
        bridge.snapshot.reset();
        bridge.enabled.store(false, std::memory_order_release);
        return bridge.revision;
    }
    if (bridge.request && SameSpatialDebugRequest(bridge.request->request, request)) {
        return bridge.revision;
    }
    PhysicsSpatialDebugRequest value = request;
    value.physics.selected = {};
    value.physics.selectedWorldEpoch = 0;
    ++bridge.revision;
    bridge.request = std::make_shared<const SpatialDebugRequestState>(
        SpatialDebugRequestState{std::move(value), bridge.revision});
    bridge.snapshot.reset();
    bridge.enabled.store(true, std::memory_order_release);
    return bridge.revision;
}

void PhysicsSystem::InvalidateSpatialDebugSnapshot()
{
    SetSpatialDebugRequest({});
}

std::shared_ptr<const PhysicsSpatialDebugSnapshot>
PhysicsSystem::GetSpatialDebugSnapshot(uint64_t sceneGeneration)
{
    auto& bridge = GetSpatialDebugBridge();
    if (!bridge.enabled.load(std::memory_order_acquire)) {
        return {};
    }
    std::scoped_lock lock(bridge.mutex);
    return bridge.snapshot && bridge.snapshot->sceneGeneration == sceneGeneration
        && bridge.snapshot->revision == bridge.revision ? bridge.snapshot : nullptr;
}

ComponentAccess PhysicsSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<ColliderComponent, RigidBodyComponent, TargetPointComponent, Transform, WheelColliderComponent>()
        .Writes<RigidBodyComponent, CharacterControllerComponent, VolumeComponent, WaterComponent,
                WaterZoneComponent, WaterExclusionComponent, JointComponent>();
}

void PhysicsSystem::Update(SystemContext& ctx)
{
    Scene& scene = ctx.scene;
    physics::World& world = ctx.world;
    const float dt = ctx.fixedDt;
    FBZZ_PROFILE_SCOPE("PhysicsSystem");

    Script::SetPhysicsWorld(&world);

    // コライダーの所有者と体積を集める作業領域は、固定ステップの間で容量を再利用する。
    static thread_local ColliderOwnerMap colliderOwners;
    colliderOwners.clear();
    colliderOwners.reserve(
        scene.GetEntities<AabbColliderComponent>().size() +
        scene.GetEntities<BoxColliderComponent>().size() +
        scene.GetEntities<SphereColliderComponent>().size() +
        scene.GetEntities<CapsuleColliderComponent>().size() +
        scene.GetEntities<CylinderColliderComponent>().size() +
        scene.GetEntities<MeshColliderComponent>().size() +
        scene.GetEntities<ConvexHullColliderComponent>().size() +
        scene.GetEntities<TerrainColliderComponent>().size());
    static thread_local BodyVolumeMap bodyVolumes;
    bodyVolumes.clear();

    // Scene が今ステップで申告した要素を World に同期する。
    world.BeginSceneSync();

    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::SyncRigidBodies");
        for (EntityID id : scene.GetEntities<RigidBodyComponent>()) {
            GameObject* go = scene.GetGameObject(id);
            auto* rigidBodyComponent = scene.GetComponent<RigidBodyComponent>(id);
            if (!go || !go->activeInHierarchy()) {
                continue;
            }
            if (!rigidBodyComponent || !rigidBodyComponent->enabled || !rigidBodyComponent->rigidBody) {
                continue;
            }

            // 動的剛体は、Scene 側が前回の物理確定姿勢を明示的に変えたときだけテレポートする。
            const bool copyScenePose = rigidBodyComponent->rigidBody->IsStatic()
                || PoseChanged(*rigidBodyComponent, go->transform);
            if (copyScenePose) {
                rigidBodyComponent->rigidBody->SetPosition(go->transform.worldPosition);
                rigidBodyComponent->rigidBody->SetRotation(go->transform.worldRotation);
                rigidBodyComponent->ResetPhysicsSyncState(
                    go->transform.worldPosition, go->transform.worldRotation);
            }

            // 制作値の正本はコンポーネント。適用後に World が返した登録ハンドルを保持する。
            rigidBodyComponent->rigidBody->SetFlowCoupling(rigidBodyComponent->flowCoupling);
            rigidBodyComponent->bodyHandle = world.Registry().SyncBody(
                rigidBodyComponent->bodyHandle, rigidBodyComponent->rigidBody.get());
        }
    }

    // 密度から質量を出す剛体は、コライダー同期の中で体積 × 密度を積算するため、ここで
    // 累算器をゼロに戻す。コライダー側で積むのは、1 つの GameObject に複数のコライダーが
    // 付くことがあり (胴 + 頭のカプセル等) 質量は全部の体積の合計であるべきで、コライダー
    // 走査はどのみち毎フレーム行うのでそこに相乗りするのが最も安いため。
    for (EntityID id : scene.GetEntities<RigidBodyComponent>()) {
        auto* rb = scene.GetComponent<RigidBodyComponent>(id);
        if (rb && rb->massMode == MassMode::FromDensity) {
            rb->computedMass = 0.0f;
        }
    }

    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::SyncColliders");
        SyncColliderComponents<AabbColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
        SyncColliderComponents<BoxColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
        SyncColliderComponents<SphereColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
        SyncColliderComponents<CapsuleColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
        SyncColliderComponents<CylinderColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
        SyncColliderComponents<MeshColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
        SyncColliderComponents<ConvexHullColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
        SyncColliderComponents<TerrainColliderComponent>(scene, world, colliderOwners, bodyVolumes, dt);
    }

    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::SyncWaterVolumes");
        PrepareWaterSimulationSurfaces(scene);
        PrepareWaterDepthFields(scene, WaterSurfaceReadView::SIMULATION);
        std::shared_ptr<const physics::BodyRadiusMap> radii;
        for (EntityID id : scene.GetEntities<WaterComponent>()) {
            auto* water = scene.GetComponent<WaterComponent>(id);
            GameObject* go = scene.GetGameObject(id);
            if (!water) {
                continue;
            }

            // ゾーンに統合された水面は、ゾーン所有者が登録する一つの浮力領域を使う。
            if (WaterSurfaceZoneOwner(*water, WaterSurfaceReadView::SIMULATION).IsValid()) {
                water->volumeHandle = {};
                continue;
            }
            if (!go || !go->activeInHierarchy()) {
                continue;
            }
            if (!water->enabled || !water->buoyancyEnabled) {
                continue;
            }

            const Transform& pose = WaterSurfaceTransform(*water, go->transform,
                WaterSurfaceReadView::SIMULATION);
            if (!IsWaterSurfaceSupported(*water, pose, WaterSurfaceReadView::SIMULATION)) {
                continue;
            }
            // 半径表は水面が 1 枚でもあるときだけ作り、全水面で共有する。
            if (!radii) {
                radii = physics::MakeBodyRadii(bodyVolumes);
            }
            water->volumeHandle = world.Registry().SyncVolume(
                water->volumeHandle,
                std::make_unique<physics::FluidVolume>(
                    MakeWaterFluidDesc(*water, pose, scene.FlowFrame().fields, radii, ctx.time, dt)));
        }
    }

    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::SyncFlowVolume");
        m_flowVolumeHandle = SyncFlowVolume(scene, world, m_flowVolumeHandle, ctx.time);
    }

    // 関節は剛体と同じ «毎フレーム申告» で寿命を持つ。申告が途切れた制約は
    // EndSceneSync が破棄するので、Scene 側に «外す» 経路は要らない。
    SyncJointComponents(scene, world);

    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::ApplyDensityMass");
        for (EntityID id : scene.GetEntities<RigidBodyComponent>()) {
            auto* rb = scene.GetComponent<RigidBodyComponent>(id);
            GameObject* go = scene.GetGameObject(id);
            if (!go || !go->activeInHierarchy() || !rb ||
                rb->massMode != MassMode::FromDensity || !rb->rigidBody) {
                continue;
            }
            // コライダーが 1 つも付いていない (= 体積 0) 剛体を質量 0 にすると
            // invMass が無限大になり、わずかな接触で吹き飛ぶ。下限で守る。
            constexpr float MIN_MASS = 0.001f;
            rb->rigidBody->SetMass(std::max(rb->computedMass, MIN_MASS));
        }
    }

    // 剛体の状態をワールドへ送り、ホイールのサスペンションを適用する。
    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::SubmitSceneState");
        world.EndSceneSync();
    }
    ApplyWheelSuspension(scene, world, dt);

    // 空間デバッグの要求を、物理ワールドへ伝える。
    const auto spatialDebugRequest = ReadSpatialDebugRequest(scene.GetRenderSceneGeneration());
    if (spatialDebugRequest) {
        auto request = spatialDebugRequest->request.physics;
        request.selected = ResolveSelectedCollider(scene, spatialDebugRequest->request.selectedEntity, colliderOwners);
        request.selectedWorldEpoch = world.GetBroadPhaseDebugWorldEpoch();
        world.SetBroadPhaseDebugRequest(request);
    } else {
        world.SetBroadPhaseDebugRequest({});
    }
    // 物理を 1 ステップ進め、デバッグ情報を公開する。
    {
        FBZZ_PROFILE_SCOPE("physics::World::Step");
        BeginWaterInteractionPhysicsStep(scene, dt);
        world.Step(dt);
    }
    if (spatialDebugRequest) {
        PublishSpatialDebugSnapshot(spatialDebugRequest, world.GetBroadPhaseDebugSnapshot(),
            world.GetBroadPhaseDebugWorldEpoch());
    }
    // 衝突イベントを、各オブジェクトへ配る。
    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::DispatchCollisionEvents");
        DispatchCollisionEvents(scene, world, colliderOwners);
    }

    // 物理の結果を、トランスフォームへ書き戻す。
    {
        FBZZ_PROFILE_SCOPE("PhysicsSystem::WriteBackTransforms");
        for (EntityID id : scene.GetEntities<RigidBodyComponent>()) {
            GameObject* go = scene.GetGameObject(id);
            auto* rb = scene.GetComponent<RigidBodyComponent>(id);
            if (!go || !go->activeInHierarchy() || !rb || !rb->enabled || !rb->rigidBody) {
                continue;
            }
            const math::Vector3 position = rb->rigidBody->GetPosition();
            const math::Quaternion rotation = rb->rigidBody->GetRotation();
            rb->CommitPhysicsSyncState(position, rotation);
            WriteWorldPoseToTransform(*go, position, rotation);
        }
    }
}

}
