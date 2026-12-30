/// @file    TransformSystemTests.cpp
/// @brief   描画補間の階層同期と Gameplay 姿勢処理の同期境界を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/VFX/VFXLineSystem.hpp>
#include <Engine/Scene/Systems/VFX/VFXBeamSystem.hpp>
#include <Engine/Scene/Systems/Navigation/NavMeshPatrolSystem.hpp>
#include <Engine/Scene/Systems/Navigation/NavMeshBakeSystem.hpp>
#include <Engine/Scene/Systems/Geometry/LODSystem.hpp>
#include <Engine/Scene/Components/VFX/VFXBeamComponent.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Physics/ConstraintComponents.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/Systems/Gameplay/GameplayComponentSystems.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Physics/World/World.hpp>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>
#include <xmmintrin.h>

namespace fbzz::tests {
namespace {

/// @note 実デバイスを作らず、姿勢処理の資源可用性だけを通常の ResourceManager で表す。
class PoseCpuRenderer final : public renderer::IRenderer {
public:
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override {}
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string&) override { return {}; }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
};

class TransformSystemTest : public testkit::EngineFixture {
protected:
    scene::Scene m_scene;
    physics::World m_world;

    SystemContext Context(bool simulating = true)
    {
        return {m_scene, m_world, nullptr, nullptr, 1.0f / 60.0f, 1.0f / 60.0f,
            simulating, simulating, 0.5f};
    }

    std::pair<scene::GameObject*, scene::GameObject*> InterpolatedHierarchy()
    {
        auto& root = m_scene.CreateGameObject("Body");
        auto& child = m_scene.CreateGameObject("Child");
        child.SetParent(root);
        root.transform.position = {10.0f, 0.0f, 0.0f};
        child.transform.position = {2.0f, 0.0f, 0.0f};
        child.SetActive(false);
        scene::RigidBodyComponent body;
        body.rigidBody = std::make_unique<physics::RigidBody>();
        body.rigidBody->SetPosition(root.transform.position);
        body.ResetPhysicsSyncState(math::Vector3::ZERO, math::Quaternion::Identity());
        body.CommitPhysicsSyncState(root.transform.position, math::Quaternion::Identity());
        root.AddComponent<scene::RigidBodyComponent>(std::move(body));
        auto context = Context();
        scene::TransformLateUpdate system;
        system.Update(context);
        return {&root, &child};
    }

    void ExpectInterpolatedHierarchy(const scene::GameObject& root, const scene::GameObject& child)
    {
        EXPECT_VEC3_NEAR(root.transform.worldPosition, (math::Vector3{5.0f, 0.0f, 0.0f}), testkit::kTolerance);
        EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{7.0f, 0.0f, 0.0f}), testkit::kTolerance);
        EXPECT_VEC3_NEAR(root.transform.position, (math::Vector3{10.0f, 0.0f, 0.0f}), testkit::kTolerance);
        EXPECT_VEC3_NEAR(child.transform.position, (math::Vector3{2.0f, 0.0f, 0.0f}), testkit::kTolerance);
    }
};

/// @brief 描画補間はローカル姿勢と物理姿勢を変更しない。
TEST_F(TransformSystemTest, LateUpdateInterpolatesWorldPoseWithoutChangingLocalOrPhysicsPose)
{
    auto [root, child] = InterpolatedHierarchy();
    auto& body = *root->GetComponent<scene::RigidBodyComponent>();
    const math::Quaternion quarterTurn = math::Quaternion::FromAxisAngle(math::Vector3::UP, math::ToRad(90.0f));
    root->transform.rotation = quarterTurn;
    root->transform.scale = {2.0f, 3.0f, 4.0f};
    child->transform.position = {0.0f, 0.0f, 1.0f};
    body.rigidBody->SetRotation(quarterTurn);
    body.lastPhysicsRotation = quarterTurn;
    auto& unrelated = m_scene.CreateGameObject("Unrelated");
    unrelated.transform.position = {20.0f, 0.0f, 0.0f};
    auto context = Context();

    scene::TransformLateUpdate system;
    system.Update(context);

    const math::Quaternion halfTurn = math::Quaternion::FromAxisAngle(math::Vector3::UP, math::ToRad(45.0f));
    EXPECT_QUAT_NEAR(root->transform.worldRotation, halfTurn, testkit::kLooseTolerance);
    EXPECT_VEC3_NEAR(root->transform.worldPosition, (math::Vector3{5.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(child->transform.worldPosition, (math::Vector3{7.8284271f, 0.0f, 2.8284271f}), testkit::kLooseTolerance);
    EXPECT_VEC3_NEAR(child->transform.worldScale, (math::Vector3{2.0f, 3.0f, 4.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(unrelated.transform.worldPosition, unrelated.transform.position, testkit::kTolerance);
    EXPECT_VEC3_NEAR(root->transform.position, (math::Vector3{10.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_QUAT_NEAR(root->transform.rotation, quarterTurn, testkit::kTolerance);
    EXPECT_VEC3_NEAR(body.rigidBody->GetPosition(), root->transform.position, testkit::kTolerance);
    EXPECT_QUAT_NEAR(body.rigidBody->GetRotation(), quarterTurn, testkit::kTolerance);

    scene::TransformPostPhysics postPhysics;
    postPhysics.Update(context);
    EXPECT_VEC3_NEAR(root->transform.worldPosition, root->transform.position, testkit::kTolerance);
    EXPECT_VEC3_NEAR(child->transform.worldPosition, (math::Vector3{14.0f, 0.0f, 0.0f}), testkit::kLooseTolerance);
}

/// @brief 空のゲーム姿勢システムは補間済みの階層を保持する。
TEST_F(TransformSystemTest, EmptyGameplayPoseSystemsPreserveTheInterpolatedHierarchy)
{
    auto [root, child] = InterpolatedHierarchy();
    auto& camera = m_scene.CreateGameObject("Camera");
    camera.AddComponent<scene::CameraComponent>().isMain = true;
    auto context = Context();
    scene::ConstraintSystem constraints;
    scene::SplineSystem spline;
    scene::CameraRigSystem rig;
    scene::BillboardSystem billboard;

    constraints.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    spline.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    rig.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    billboard.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
}

/// @brief 無効または参照未解決の姿勢システムは補間済みの階層を保持する。
TEST_F(TransformSystemTest, DisabledAndUnresolvedGameplayPoseSystemsPreserveTheInterpolatedHierarchy)
{
    auto [root, child] = InterpolatedHierarchy();
    auto& unused = m_scene.CreateGameObject("Unused");
    unused.AddComponent<scene::SocketAttachmentComponent>().enabled = false;
    unused.AddComponent<scene::TransformConstraintComponent>().enabled = false;
    unused.AddComponent<scene::SplineFollowerComponent>();
    unused.AddComponent<scene::CameraFollowComponent>();
    unused.AddComponent<scene::CameraBlendComponent>().playing = true;
    unused.AddComponent<scene::CameraShakeComponent>().enabled = false;
    unused.AddComponent<scene::BillboardComponent>().enabled = false;
    unused.AddComponent<scene::CameraComponent>().isMain = true;
    auto context = Context();
    scene::ConstraintSystem constraints;
    scene::SplineSystem spline;
    scene::CameraRigSystem rig;
    scene::BillboardSystem billboard;

    constraints.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    spline.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    rig.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    billboard.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
}

/// @brief Animator の同期点は資源と稼働中の有効な所有者を要求する。
TEST_F(TransformSystemTest, AnimatorBarrierRequiresResourcesAndAnActiveEnabledOwner)
{
    auto& owner = m_scene.CreateGameObject("Owner");
    auto& animator = owner.AddComponent<scene::AnimatorComponent>();
    auto& child = m_scene.CreateGameObject("NonBoneChild");
    child.SetParent(owner);
    child.transform.position = {2.0f, 0.0f, 0.0f};
    scene::FlushWorldTransforms(m_scene);
    scene::SetWorldPose(owner, {10.0f, 0.0f, 0.0f}, math::Quaternion::Identity(), math::Vector3::ONE);
    auto context = Context();
    scene::ConstraintSystem system;

    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{2.0f, 0.0f, 0.0f}), testkit::kTolerance);

    PoseCpuRenderer cpuRenderer;
    renderer::ResourceManager resources(cpuRenderer);
    context.resources = &resources;
    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{12.0f, 0.0f, 0.0f}), testkit::kTolerance);

    animator.enabled = false;
    scene::SetWorldPose(owner, {20.0f, 0.0f, 0.0f}, math::Quaternion::Identity(), math::Vector3::ONE);
    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{12.0f, 0.0f, 0.0f}), testkit::kTolerance);

    animator.enabled = true;
    owner.SetActive(false);
    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{12.0f, 0.0f, 0.0f}), testkit::kTolerance);

    owner.SetActive(true);
    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{22.0f, 0.0f, 0.0f}), testkit::kTolerance);
}

/// @brief ボーン姿勢の同期点は資源を持たないラグドールを含む非ボーンの子を更新する。
TEST_F(TransformSystemTest, BonePoseProducerBarrierUpdatesNonBoneChildrenIncludingResourceFreeRagdoll)
{
    auto& owner = m_scene.CreateGameObject("Owner");
    auto& child = m_scene.CreateGameObject("NonBoneChild");
    child.SetParent(owner);
    child.transform.position = {2.0f, 0.0f, 0.0f};
    child.SetActive(false);
    scene::FlushWorldTransforms(m_scene);
    PoseCpuRenderer cpuRenderer;
    renderer::ResourceManager resources(cpuRenderer);
    auto context = Context();
    context.resources = &resources;
    scene::ConstraintSystem system;

    owner.AddComponent<scene::IKSolverComponent>();
    scene::SetWorldPose(owner, {10.0f, 0.0f, 0.0f}, math::Quaternion::Identity(), math::Vector3::ONE);
    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{12.0f, 0.0f, 0.0f}), testkit::kTolerance);

    owner.RemoveComponent<scene::IKSolverComponent>();
    owner.AddComponent<scene::SpringBoneComponent>();
    scene::SetWorldPose(owner, {20.0f, 0.0f, 0.0f}, math::Quaternion::Identity(), math::Vector3::ONE);
    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{22.0f, 0.0f, 0.0f}), testkit::kTolerance);

    owner.RemoveComponent<scene::SpringBoneComponent>();
    owner.AddComponent<scene::RagdollComponent>();
    context.resources = nullptr;
    scene::SetWorldPose(owner, {30.0f, 0.0f, 0.0f}, math::Quaternion::Identity(), math::Vector3::ONE);
    system.Update(context);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{32.0f, 0.0f, 0.0f}), testkit::kTolerance);
}

/// @brief 変換拘束はソケット取り付けが完了した姿勢を読む。
TEST_F(TransformSystemTest, TransformConstraintsObserveTheCompletedSocketAttachmentStage)
{
    auto& target = m_scene.CreateGameObject("Target");
    target.transform.position = {10.0f, 0.0f, 0.0f};
    auto& socket = m_scene.CreateGameObject("Socket");
    socket.SetParent(target);
    socket.transform.position = {3.0f, 0.0f, 0.0f};
    auto& attached = m_scene.CreateGameObject("Attached");
    auto& attachment = attached.AddComponent<scene::SocketAttachmentComponent>();
    attachment.target.id = target.GetID();
    attachment.socketName = socket.name;
    attachment.followRotation = false;
    auto& constrained = m_scene.CreateGameObject("Constrained");
    auto& constraint = constrained.AddComponent<scene::TransformConstraintComponent>();
    constraint.target.id = attached.GetID();
    constraint.mode = scene::TransformConstraintMode::Position;
    constraint.maintainOffset = false;
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(constrained);
    child.transform.position = {2.0f, 0.0f, 0.0f};
    child.SetActive(false);
    auto context = Context();

    scene::ConstraintSystem system;
    system.Update(context);

    EXPECT_VEC3_NEAR(attached.transform.worldPosition, (math::Vector3{13.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(constrained.transform.worldPosition, attached.transform.worldPosition, testkit::kTolerance);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{15.0f, 0.0f, 0.0f}), testkit::kTolerance);
}

/// @brief スプライン追従は拘束パスなしでも入力姿勢を同期する。
TEST_F(TransformSystemTest, SplineFollowerSynchronizesItsInputsWithoutAConstraintPass)
{
    auto& splineParent = m_scene.CreateGameObject("SplineParent");
    splineParent.transform.position = {10.0f, 0.0f, 0.0f};
    splineParent.transform.scale = {2.0f, 2.0f, 2.0f};
    auto& splineObject = m_scene.CreateGameObject("Spline");
    splineObject.SetParent(splineParent);
    splineObject.transform.position = {1.0f, 0.0f, 0.0f};
    splineObject.AddComponent<scene::SplineComponent>().points = {{3.0f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f}};
    auto& followerParent = m_scene.CreateGameObject("FollowerParent");
    followerParent.transform.position = {4.0f, 0.0f, 0.0f};
    followerParent.transform.scale = {2.0f, 2.0f, 2.0f};
    auto& followerObject = m_scene.CreateGameObject("Follower");
    followerObject.SetParent(followerParent);
    auto& follower = followerObject.AddComponent<scene::SplineFollowerComponent>();
    follower.spline.id = splineObject.GetID();
    follower.playing = false;
    follower.orientToPath = false;
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(followerObject);
    child.transform.position = {1.0f, 0.0f, 0.0f};
    child.SetActive(false);
    auto context = Context();

    scene::SplineSystem system;
    system.Update(context);

    EXPECT_VEC3_NEAR(followerObject.transform.position, (math::Vector3{7.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(followerObject.transform.worldPosition, (math::Vector3{18.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{20.0f, 0.0f, 0.0f}), testkit::kTolerance);
}

/// @brief 拘束による小さな位置変更も非アクティブな子へ反映する。
TEST_F(TransformSystemTest, ConstraintPropagatesSmallPositionChangesToInactiveChildren)
{
    auto& target = m_scene.CreateGameObject("Target");
    target.transform.position = {0.0000005f, 0.0f, 0.0f};
    auto& constrained = m_scene.CreateGameObject("Constrained");
    auto& constraint = constrained.AddComponent<scene::TransformConstraintComponent>();
    constraint.target.id = target.GetID();
    constraint.mode = scene::TransformConstraintMode::Position;
    constraint.maintainOffset = false;
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(constrained);
    child.SetActive(false);
    auto context = Context();

    scene::ConstraintSystem system;
    system.Update(context);

    EXPECT_VEC3_NEAR(constrained.transform.worldPosition, target.transform.position, 0.00000001f);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, target.transform.position, 0.00000001f);
}

/// @brief カメラ追従は現在の入力と非アクティブな子孫を同期する。
TEST_F(TransformSystemTest, CameraFollowSynchronizesCurrentInputsAndInactiveDescendants)
{
    auto& targetParent = m_scene.CreateGameObject("TargetParent");
    targetParent.transform.position = {10.0f, 0.0f, 0.0f};
    auto& target = m_scene.CreateGameObject("Target");
    target.SetParent(targetParent);
    target.transform.position = {2.0f, 0.0f, 0.0f};
    auto& cameraParent = m_scene.CreateGameObject("CameraParent");
    cameraParent.transform.position = {4.0f, 0.0f, 0.0f};
    cameraParent.transform.scale = {2.0f, 2.0f, 2.0f};
    auto& camera = m_scene.CreateGameObject("Camera");
    camera.SetParent(cameraParent);
    auto& follow = camera.AddComponent<scene::CameraFollowComponent>();
    follow.target.id = target.GetID();
    follow.offset = math::Vector3::ZERO;
    follow.positionDamping = 0.0f;
    follow.lookAtTarget = false;
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(camera);
    child.transform.position = {1.0f, 0.0f, 0.0f};
    child.SetActive(false);
    auto context = Context();

    scene::CameraRigSystem system;
    system.Update(context);

    EXPECT_VEC3_NEAR(camera.transform.position, (math::Vector3{4.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(camera.transform.worldPosition, (math::Vector3{12.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{14.0f, 0.0f, 0.0f}), testkit::kTolerance);
}

/// @brief カメラシェイクを無効にすると前回のオフセットを除去する。
TEST_F(TransformSystemTest, DisablingCameraShakeStillRemovesItsPreviouslyAppliedPose)
{
    auto& camera = m_scene.CreateGameObject("Camera");
    camera.transform.position = {7.0f, 0.0f, 0.0f};
    const math::Quaternion quarterTurn = math::Quaternion::FromAxisAngle(math::Vector3::UP, math::ToRad(90.0f));
    camera.transform.rotation = quarterTurn;
    auto& shake = camera.AddComponent<scene::CameraShakeComponent>();
    shake.enabled = false;
    shake.runtimeInitialized = true;
    shake.appliedPositionOffset = {2.0f, 0.0f, 0.0f};
    shake.appliedRotationOffset = quarterTurn;
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(camera);
    child.transform.position = {1.0f, 0.0f, 0.0f};
    child.SetActive(false);
    auto context = Context();

    scene::CameraRigSystem system;
    system.Update(context);

    EXPECT_VEC3_NEAR(camera.transform.position, (math::Vector3{5.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(camera.transform.worldPosition, camera.transform.position, testkit::kTolerance);
    EXPECT_QUAT_NEAR(camera.transform.worldRotation, math::Quaternion::Identity(), testkit::kTolerance);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{6.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(shake.appliedPositionOffset, math::Vector3::ZERO, testkit::kTolerance);
    EXPECT_QUAT_NEAR(shake.appliedRotationOffset, math::Quaternion::Identity(), testkit::kTolerance);
}

/// @brief ビルボードは現在のカメラ姿勢を使い、非アクティブな子孫も同期する。
TEST_F(TransformSystemTest, BillboardUsesTheCurrentCameraPoseAndSynchronizesInactiveDescendants)
{
    auto& camera = m_scene.CreateGameObject("Camera");
    camera.AddComponent<scene::CameraComponent>().isMain = true;
    const math::Quaternion quarterTurn = math::Quaternion::FromAxisAngle(math::Vector3::UP, math::ToRad(90.0f));
    camera.transform.rotation = quarterTurn;
    auto& billboard = m_scene.CreateGameObject("Billboard");
    billboard.AddComponent<scene::BillboardComponent>().mode = scene::BillboardMode::MatchCamera;
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(billboard);
    child.transform.position = {0.0f, 0.0f, 2.0f};
    child.SetActive(false);
    auto context = Context();

    scene::BillboardSystem system;
    system.Update(context);

    EXPECT_QUAT_NEAR(billboard.transform.worldRotation, quarterTurn, testkit::kTolerance);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{2.0f, 0.0f, 0.0f}), testkit::kLooseTolerance);
}

/// @brief 物理前の初期化はチャンク内の剛体を同期し、既存の同期状態を保持する。
TEST_F(TransformSystemTest, PrePhysicsInitializesChunkedBodiesAndPreservesExistingSyncState)
{
    for (int index = 0; index < 129; ++index) {
        auto& object = m_scene.CreateGameObject("Body");
        object.transform.position = {static_cast<float>(index + 10), 0.0f, 0.0f};
        scene::RigidBodyComponent body;
        body.rigidBody = std::make_unique<physics::RigidBody>();
        if (index == 0) {
            body.enabled = false;
        }
        if (index == 64) {
            body.rigidBody->SetPosition({99.0f, 0.0f, 0.0f});
            body.ResetPhysicsSyncState({99.0f, 0.0f, 0.0f}, math::Quaternion::Identity());
        }
        object.AddComponent<scene::RigidBodyComponent>(std::move(body));
    }
    auto context = Context();

    scene::TransformPrePhysics system;
    system.Update(context);

    int index = 0;
    for (auto& object : m_scene.GameObjects()) {
        const auto& body = *object.GetComponent<scene::RigidBodyComponent>();
        const math::Vector3 expected{index == 0 ? 0.0f : index == 64 ? 99.0f : static_cast<float>(index + 10), 0.0f, 0.0f};
        EXPECT_VEC3_NEAR(body.rigidBody->GetPosition(), expected, testkit::kTolerance);
        EXPECT_EQ(body.hasPhysicsSyncState, index != 0);
        if (index != 0) {
            EXPECT_VEC3_NEAR(body.lastPhysicsPosition, expected, testkit::kTolerance);
        }
        ++index;
    }
}

/// @brief 値コピーを起点にしても、シーン内の子は登録された親のワールド姿勢を使う。
TEST_F(TransformSystemTest, FlushFromAValueCopyUsesTheRegisteredParent)
{
    auto& root = m_scene.CreateGameObject("Root");
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(root);
    root.transform.position.x = 10.0f;
    child.transform.position.x = 2.0f;
    scene::FlushWorldTransforms(root);

    auto copy = root;
    copy.transform.position.x = 100.0f;
    root.transform.position.x = 30.0f;
    child.transform.position.x = 3.0f;
    scene::FlushWorldTransforms(copy);

    EXPECT_FLOAT_EQ(copy.transform.worldPosition.x, 100.0f);
    EXPECT_FLOAT_EQ(root.transform.worldPosition.x, 10.0f);
    EXPECT_FLOAT_EQ(child.transform.worldPosition.x, 13.0f);
}

/// @brief 幅の広い階層とシーン差し替えをまたいで作業領域を再利用する。
TEST_F(TransformSystemTest, ReusesTraversalStorageAcrossWideHierarchiesAndSceneReplacement)
{
    auto& root = m_scene.CreateGameObject("Wide root");
    root.transform.position = {10, 0, 0};
    for (int index = 0; index < 512; ++index) {
        auto& child = m_scene.CreateGameObject("Child");
        child.SetParent(root);
        child.transform.position = {static_cast<float>(index), 0, 0};
        child.SetActive(false);
    }
    scene::FlushWorldTransforms(m_scene);
    for (int index = 0; index < root.GetChildCount(); ++index)
        EXPECT_FLOAT_EQ(root.GetChild(index)->transform.worldPosition.x, 10.0f + index);
    root.transform.position.x = 20;
    scene::FlushWorldTransforms(root);
    for (int index = 0; index < root.GetChildCount(); ++index)
        EXPECT_FLOAT_EQ(root.GetChild(index)->transform.worldPosition.x, 20.0f + index);
    m_scene.Clear();
    auto& replacement = m_scene.CreateGameObject("Replacement");
    replacement.transform.position = {-3, 2, 1};
    scene::FlushWorldTransforms(replacement);
    scene::FlushWorldTransforms(m_scene);
    EXPECT_VEC3_NEAR(replacement.transform.worldPosition, replacement.transform.position, testkit::kTolerance);
}

} /// @note namespace
/// @brief 任意コンシューマーが空のときは補間を維持し、描画の可視状態を初期化する。
TEST_F(TransformSystemTest, EmptyOptionalConsumersPreserveInterpolationAndResetRendererVisibility)
{
    auto [root, child] = InterpolatedHierarchy();
    auto& mesh = root->AddComponent<scene::MeshRenderer>();
    mesh.enabled = false;
    mesh.lodVisible = false;
    mesh.lodDither = 0.75f;
    auto& skinned = child->AddComponent<scene::SkinnedMeshRenderer>();
    skinned.enabled = false;
    skinned.lodVisible = false;
    skinned.lodDither = -0.25f;
    auto context = Context();

    scene::LODSystem{}.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    EXPECT_TRUE(mesh.lodVisible);
    EXPECT_FLOAT_EQ(mesh.lodDither, 0.0f);
    EXPECT_FALSE(mesh.enabled);
    EXPECT_TRUE(skinned.lodVisible);
    EXPECT_FLOAT_EQ(skinned.lodDither, 0.0f);
    EXPECT_FALSE(skinned.enabled);

    scene::VFXBeamSystem{}.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    scene::VFXLineSystem{}.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    scene::NavMeshPatrolSystem{}.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
    scene::NavMeshBakeSystem{}.Update(context);
    ExpectInterpolatedHierarchy(*root, *child);
}

/// @brief LODGroup の無い Scene では、描画部品が増えたときだけ、全部の表示の状態を戻して回る。
TEST_F(TransformSystemTest, LodStatesAreRestoredOnlyWhenTheRenderersChange)
{
    const bool wasEnabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(true);
    m_scene.CreateGameObject("Static").AddComponent<scene::MeshRenderer>();
    scene::LODSystem system;
    const auto countRestores = [&] {
        auto context = Context();
        profiler::Profiler::BeginFrame();
        system.Update(context);
        profiler::Profiler::EndFrame();
        const auto& records = profiler::Profiler::GetLastFrameRecords();
        return std::count_if(records.begin(), records.end(), [](const auto& record) {
            return std::string_view(record.name) == "LODSystem::RestoreRenderers";
        });
    };
    EXPECT_EQ(countRestores(), 1);
    EXPECT_EQ(countRestores(), 0);

    auto& mesh = m_scene.CreateGameObject("Added mesh").AddComponent<scene::MeshRenderer>();
    mesh.lodVisible = false;
    EXPECT_EQ(countRestores(), 1);
    EXPECT_TRUE(mesh.lodVisible);
    auto& skin = m_scene.CreateGameObject("Added skin").AddComponent<scene::SkinnedMeshRenderer>();
    skin.lodVisible = false;
    EXPECT_EQ(countRestores(), 1);
    EXPECT_TRUE(skin.lodVisible);
    EXPECT_EQ(countRestores(), 0);

    // 全部を作り直した Scene は、部品の数が同じでも別の顔ぶれ。
    m_scene.Clear();
    auto& replacement = m_scene.CreateGameObject("Replacement").AddComponent<scene::MeshRenderer>();
    replacement.lodVisible = false;
    EXPECT_EQ(countRestores(), 1);
    EXPECT_TRUE(replacement.lodVisible);
    profiler::Profiler::SetEnabled(wasEnabled);
}

/// @brief 更新する Scene が替わったら、部品の増え方が前の Scene と同じでも、表示の状態を戻す。
TEST_F(TransformSystemTest, LodStatesAreRestoredInEverySceneTheSystemVisits)
{
    scene::Scene other;
    auto& mesh = m_scene.CreateGameObject("Mesh").AddComponent<scene::MeshRenderer>();
    auto& otherMesh = other.CreateGameObject("Mesh").AddComponent<scene::MeshRenderer>();
    mesh.lodVisible = false;
    otherMesh.lodVisible = false;
    auto context = Context();
    SystemContext otherContext{other, m_world, nullptr, nullptr, 1.0f / 60.0f, 1.0f / 60.0f, true, true, 0.5f};

    scene::LODSystem system;
    system.Update(context);
    system.Update(otherContext);
    EXPECT_TRUE(mesh.lodVisible);
    EXPECT_TRUE(otherMesh.lodVisible);
}

/// @brief LODGroup が隠した描画部品は、LODGroup を消した次の更新で表示へ戻る。
TEST_F(TransformSystemTest, RemovingALodGroupRestoresTheRenderersItHid)
{
    m_scene.CreateGameObject("Camera").AddComponent<scene::CameraComponent>().isMain = true;
    auto& nearLevel = m_scene.CreateGameObject("Near level");
    auto& farLevel = m_scene.CreateGameObject("Far level");
    auto& nearMesh = nearLevel.AddComponent<scene::MeshRenderer>();
    auto& farMesh = farLevel.AddComponent<scene::MeshRenderer>();
    auto& owner = m_scene.CreateGameObject("Group");
    scene::LODSystem system;
    auto context = Context();
    system.Update(context);

    // 高さの割合が 0 以上なら選ぶ 1 段目を必ず使い、2 段目は隠れたままになる。
    auto& group = owner.AddComponent<scene::LODGroupComponent>();
    group.levels.resize(2);
    for (auto& level : group.levels) {
        level.screenRelativeHeight = 0.0f;
    }
    group.levels[0].renderers.push_back({nearLevel.instanceId, nearLevel.GetID()});
    group.levels[1].renderers.push_back({farLevel.instanceId, farLevel.GetID()});
    system.Update(context);
    ASSERT_TRUE(nearMesh.lodVisible);
    ASSERT_FALSE(farMesh.lodVisible);

    owner.RemoveComponent<scene::LODGroupComponent>();
    system.Update(context);
    EXPECT_TRUE(nearMesh.lodVisible);
    EXPECT_TRUE(farMesh.lodVisible);
}

/// @brief 空の更新後に追加したビームは現在の両端を同期する。
TEST_F(TransformSystemTest, BeamAddedAfterAnEmptyUpdateSynchronizesTheCurrentEndpoints)
{
    auto context = Context();
    scene::VFXBeamSystem system;
    system.Update(context);
    auto& source = m_scene.CreateGameObject("Source");
    auto& target = m_scene.CreateGameObject("Target");
    source.transform.position = {7.0f, 2.0f, 0.0f};
    target.transform.position = {20.0f, 4.0f, 0.0f};
    auto& owner = m_scene.CreateGameObject("Beam");
    auto& trail = owner.AddComponent<scene::TrailComponent>();
    auto& beam = owner.AddComponent<scene::VFXBeamComponent>();
    beam.segments = 1;
    beam.fromEntity = {source.GetID(), source.instanceId, m_scene.GetRenderSceneGeneration()};
    beam.toEntity = {target.GetID(), target.instanceId, m_scene.GetRenderSceneGeneration()};

    system.Update(context);

    ASSERT_EQ(trail.beamPoints.size(), 2u);
    EXPECT_VEC3_NEAR(trail.beamPoints.front(), source.transform.position, testkit::kTolerance);
    EXPECT_VEC3_NEAR(trail.beamPoints.back(), target.transform.position, testkit::kTolerance);
}


/// @brief 親優先の伝播は格納順に依存せず、親子関係の変更を反映する。
TEST_F(TransformSystemTest, ParentFirstPropagationIgnoresFlatStorageOrderAndTracksHierarchyEdits)
{
    auto& leaf = m_scene.CreateGameObject("Leaf");
    auto& child = m_scene.CreateGameObject("Child");
    auto& root = m_scene.CreateGameObject("Root");
    child.SetParent(root);
    leaf.SetParent(child);
    leaf.SetActive(false);
    root.transform.position = {5, 0, 0};
    child.transform.position = {2, 0, 0};
    leaf.transform.position = {1, 0, 0};
    scene::FlushWorldTransforms(m_scene);
    EXPECT_FLOAT_EQ(leaf.transform.worldPosition.x, 8.0f);
    auto context = Context();
    root.transform.position.x = 9;
    scene::TransformLateUpdate{}.Update(context);
    EXPECT_FLOAT_EQ(leaf.transform.worldPosition.x, 12.0f);
    leaf.SetParent(root);
    scene::FlushWorldTransforms(m_scene);
    EXPECT_FLOAT_EQ(leaf.transform.worldPosition.x, 10.0f);
    leaf.ClearParent();
    scene::FlushWorldTransforms(m_scene);
    EXPECT_FLOAT_EQ(leaf.transform.worldPosition.x, 1.0f);
    m_scene.Clear();
    auto& replacement = m_scene.CreateGameObject("Replacement");
    replacement.transform.position = {-7, 0, 0};
    scene::FlushWorldTransforms(m_scene);
    EXPECT_FLOAT_EQ(replacement.transform.worldPosition.x, -7.0f);
}

/// @brief 4 成分ずつの計算は、丸めの向きによらず 1 成分ずつの計算とビット単位で一致する。
TEST_F(TransformSystemTest, WorldPoseMatchesScalarArithmeticBitwiseInEveryRoundingDirection)
{
    const uint32_t saved = _mm_getcsr();
    struct RestoreControl {
        uint32_t value;
        ~RestoreControl() { _mm_setcsr(value); }
    } restore{saved};
    // Quaternion と Vector3 の演算だけで書いた、同じ順序の計算。
    const auto scalar = [](scene::Transform value, const scene::Transform& parent) {
        const math::Vector3 scaledLocal{value.position.x * parent.worldScale.x,
            value.position.y * parent.worldScale.y, value.position.z * parent.worldScale.z};
        value.worldRotation = (parent.worldRotation * value.rotation).Normalized();
        value.worldPosition = parent.worldPosition + parent.worldRotation * scaledLocal;
        value.worldScale = {parent.worldScale.x * value.scale.x,
            parent.worldScale.y * value.scale.y, parent.worldScale.z * value.scale.z};
        return value;
    };
    const float edges[] = {0.0f, -0.0f, 1e-7f, -1e-7f, 1e-38f, -1e-38f, 1.0f, -1.0f, 1e15f};
    const auto next = [&] { return Rng().NextInt(0, 6) == 0 ? edges[Rng().NextInt(0, 8)] : Rng().NextFloat(-3.0f, 3.0f); };

    int compared = 0;
    for (const uint32_t rounding : {0x0000u, 0x2000u, 0x4000u, 0x6000u}) {
        _mm_setcsr((saved & ~0x6000u) | rounding);
        for (int index = 0; index < 4000; ++index) {
            scene::Transform parent;
            parent.worldPosition = {next(), next(), next()};
            parent.worldRotation = {next(), next(), next(), next()};
            parent.worldScale = {next(), next(), next()};
            scene::Transform child;
            child.position = {next(), next(), next()};
            child.rotation = {next(), next(), next(), next()};
            child.scale = {next(), next(), next()};
            // 正規化できない回転は、代わりの値を返す別の経路なのでここでは比べない。
            if (math::NearlyZero((parent.worldRotation * child.rotation).Length())) {
                continue;
            }
            const scene::Transform expected = scalar(child, parent);
            scene::UpdateWorldTransform(child, &parent);
            ASSERT_EQ(std::memcmp(&expected, &child, sizeof(expected)), 0) << "rounding " << rounding << " index " << index;
            ++compared;
        }
    }
    EXPECT_GT(compared, 15000);
}

/// @brief 長さ 0 の回転は回転なしに置き換え、位置と倍率は計算する。
TEST_F(TransformSystemTest, ZeroLengthRotationKeepsTheIdentityFallback)
{
    scene::Transform parent;
    parent.worldPosition = {1.0f, 2.0f, 3.0f};
    parent.worldScale = {2.0f, 3.0f, 4.0f};
    scene::Transform child;
    child.position = {1.0f, 1.0f, 1.0f};
    child.rotation = {0.0f, 0.0f, 0.0f, 0.0f};

    scene::UpdateWorldTransform(child, &parent);

    EXPECT_QUAT_NEAR(child.worldRotation, math::Quaternion::Identity(), testkit::kTolerance);
    EXPECT_VEC3_NEAR(child.worldPosition, (math::Vector3{3.0f, 5.0f, 7.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(child.worldScale, (math::Vector3{2.0f, 3.0f, 4.0f}), testkit::kTolerance);
}

/// @brief 描画補間は動く剛体だけに働き、剛体を外すか個体を消した次の更新から止まる。
TEST_F(TransformSystemTest, InterpolationAppliesOnlyToMovingBodiesAndStopsWhenTheyAreRemoved)
{
    constexpr int COUNT = 40;
    constexpr int MOVING = 5;
    std::vector<scene::GameObject*> objects;
    for (int index = 0; index < COUNT; ++index) {
        auto& object = m_scene.CreateGameObject("Object");
        object.transform.position = {static_cast<float>(index), 0.0f, 0.0f};
        objects.push_back(&object);
    }
    const auto addBody = [&](int index) -> scene::RigidBodyComponent& {
        scene::RigidBodyComponent body;
        body.rigidBody = std::make_unique<physics::RigidBody>();
        body.ResetPhysicsSyncState({0.0f, 10.0f, 0.0f}, math::Quaternion::Identity());
        body.CommitPhysicsSyncState({0.0f, 20.0f, 0.0f}, math::Quaternion::Identity());
        return objects[index]->AddComponent<scene::RigidBodyComponent>(std::move(body));
    };
    addBody(MOVING);
    addBody(11).enabled = false;
    addBody(17).rigidBody->m_isStatic = true;
    addBody(23).hasPhysicsPoseHistory = false;
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(*objects[MOVING]);
    child.transform.position = {1.0f, 0.0f, 0.0f};
    const auto expectPoses = [&](bool interpolated) {
        auto context = Context();
        scene::TransformLateUpdate{}.Update(context);
        for (int index = 0; index < COUNT; ++index) {
            if (!objects[index]) {
                continue;
            }
            const math::Vector3 resting{static_cast<float>(index), 0.0f, 0.0f};
            const math::Vector3 expected = interpolated && index == MOVING ? math::Vector3{0.0f, 15.0f, 0.0f} : resting;
            EXPECT_VEC3_NEAR(objects[index]->transform.worldPosition, expected, testkit::kTolerance);
        }
    };

    expectPoses(true);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{1.0f, 15.0f, 0.0f}), testkit::kTolerance);
    objects[MOVING]->RemoveComponent<scene::RigidBodyComponent>();
    expectPoses(false);
    EXPECT_VEC3_NEAR(child.transform.worldPosition, (math::Vector3{6.0f, 0.0f, 0.0f}), testkit::kTolerance);

    addBody(MOVING);
    expectPoses(true);
    m_scene.DestroyGameObject(objects[MOVING]->GetID());
    objects[MOVING] = nullptr;
    expectPoses(false);
}

} /// @note namespace fbzz::tests
