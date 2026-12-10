/// @file    ManagedComponentServicesTests.cpp
/// @brief   runtime Component の実操作・scope拒否・recipe全件転送の回帰。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Components/Animation/MotionWarpComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Ragdoll/RagdollControls.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/Components/UI/UIAnimator.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Audio/AudioSpatialComponents.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedComponentServices.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServiceCall.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServiceSelectors.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/Physics/ManagedRagdollTransfers.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServicesBridge.hpp"
#include <array>
#include <limits>
namespace fbzz::tests {
using ComponentStatus = scene::ManagedBridgeStatus;
using ComponentOp = scene::ManagedBridgeOp;
using namespace scene::managed_detail;
class ManagedComponentServicesTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        m_previousPlay = scene::Script::IsInPlayMode();
        scene::Script::SetInPlayMode(true);
        m_object = &m_scene.CreateGameObject("Component services");
        m_view.SetContext(&m_scene, m_object);
    }
    void TearDown() override
    {
        m_transfers.EndCall(13);
        m_view.SetContext(nullptr, nullptr);
        m_scene.Clear();
        scene::Script::SetInPlayMode(m_previousPlay);
        EngineFixture::TearDown();
    }
    template<typename Selector>
    ComponentStatus Run(ComponentOp op, Selector selector, bool read, int64_t integer = 0,
        std::span<const float> values = {}, std::span<const std::string> text = {}, bool fixed = false, scene::GameObject* related = nullptr)
    {
        scene::ManagedBridgeRequest request;
        request.op = op;
        request.index = SelectorNumber(selector);
        request.flags = read ? 1 : 0;
        const scene::managed_detail::ManagedServiceCall call{m_scene, m_view, m_view, *m_object, related, request, integer, values, text, fixed};
        return scene::managed_detail::RunComponentServices(call, m_result);
    }
    ComponentStatus Names(RagdollSelector selector, int64_t integer, std::span<const float> values = {}, std::span<const std::string> text = {})
    {
        scene::ManagedBridgeRequest request;
        request.op = ComponentOp::SERVICE_RAGDOLL;
        request.index = SelectorNumber(selector);
        request.ownerId = 7;
        request.instanceId = 9;
        request.generation = 11;
        request.callId = 13;
        const scene::managed_detail::ManagedServiceCall call{m_scene, m_view, m_view, *m_object, nullptr, request, integer, values, text, true};
        return m_transfers.Run(call, m_result);
    }
    scene::Scene m_scene;
    scene::Script m_view;
    scene::GameObject* m_object = nullptr;
    scene::managed_detail::ManagedServiceResult m_result;
    scene::managed_detail::ManagedRagdollTransfers m_transfers;
    bool m_previousPlay = false;
};
/// @brief Motion warp normalizes pose and rejects degenerate input before mutation.
TEST_F(ManagedComponentServicesTest, MotionWarpNormalizesPoseAndRejectsDegenerateInputBeforeMutation)
{
    auto& warp = m_object->AddComponent<scene::MotionWarpComponent>();
    const std::array<float, 8> invalid{1, 2, 3, 0, 0, 0, 0, 0.5f}, valid{1, 2, 3, 0, 0, 0, 2, 0.5f};
    m_result.integer = 99;
    EXPECT_EQ(Run(ComponentOp::SERVICE_MOTION_WARP, MotionWarpSelector::WARP_TO_POSE, false, 0, invalid), ComponentStatus::INVALID_ARGUMENT);
    EXPECT_FALSE(warp.target.active);
    EXPECT_EQ(warp.runtimeWarpCount, 0U);
    EXPECT_EQ(m_result.integer, 99);
    ASSERT_EQ(Run(ComponentOp::SERVICE_MOTION_WARP, MotionWarpSelector::WARP_TO_POSE, false, 0, valid), ComponentStatus::OK);
    EXPECT_TRUE(warp.target.active);
    EXPECT_TRUE(warp.target.warpRotation);
    EXPECT_EQ(warp.runtimeWarpCount, 1U);
    EXPECT_VEC3_NEAR(warp.target.position, math::Vector3(1, 2, 3), testkit::kTolerance);
    EXPECT_NEAR(warp.target.rotation.w, 1, testkit::kTolerance);
    EXPECT_EQ(Run(ComponentOp::SERVICE_MOTION_WARP, MotionWarpSelector::CANCEL, true), ComponentStatus::INVALID_ARGUMENT);
    EXPECT_TRUE(warp.target.active);
    ASSERT_EQ(Run(ComponentOp::SERVICE_MOTION_WARP, MotionWarpSelector::CANCEL, false), ComponentStatus::OK);
    EXPECT_FALSE(warp.target.active);
}
/// @brief IK retarget checks scene and retains named chain and clamping.
TEST_F(ManagedComponentServicesTest, IkRetargetChecksSceneAndRetainsNamedChainAndClamping)
{
    auto& ik = m_object->AddComponent<scene::IKSolverComponent>();
    ik.chains.emplace_back();
    ik.chains[0].targetName = "Hand";
    auto& target = m_scene.CreateGameObject("Grip");
    const std::array<std::string, 1> name{"Hand"};
    ASSERT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_CHAIN_TARGET, false, 0, {}, name, false, &target), ComponentStatus::OK);
    EXPECT_EQ(ik.chains[0].targetEntity, target.GetID());
    scene::Scene other;
    auto& foreign = other.CreateGameObject("Other grip");
    EXPECT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_CHAIN_TARGET, false, 0, {}, name, false, &foreign), ComponentStatus::INVALID_ARGUMENT);
    EXPECT_EQ(ik.chains[0].targetEntity, target.GetID());
    const std::array<float, 1> weight{2};
    ASSERT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_CHAIN_WEIGHT, false, 0, weight, name), ComponentStatus::OK);
    EXPECT_NEAR(ik.chains[0].weight, 1, testkit::kTolerance);
    ASSERT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_CHAIN_TARGET, false, 0, {}, name), ComponentStatus::OK);
    EXPECT_EQ(ik.chains[0].targetEntity, scene::EntityID::INVALID);
}
/// @brief Foot tuning round-trips and rejects invalid packets atomically.
TEST_F(ManagedComponentServicesTest, FootTuningRoundTripsAndRejectsInvalidPacketsAtomically)
{
    auto& ik=m_object->AddComponent<scene::IKSolverComponent>();
    auto& chain = ik.chains.emplace_back();
    chain.type = scene::IKSolverType::FootPlace;
    chain.targetName = "Feet";
    const std::array<std::string,1> name{"Feet"},missing{"Missing"};
    std::array<float,11> settings{0.5f,1.2f,0.1f,0.01f,0.2f,0.06f,0.1f,0.5f,0.03f,0.02f,0};
    ASSERT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_FOOT_SETTINGS,false,3,settings,name),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer,1);
    ASSERT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::GET_FOOT_SETTINGS,true,0,{},name),ComponentStatus::OK);
    ASSERT_EQ(m_result.values.size(),11U);
    for(size_t i=0;i<settings.size();++i) EXPECT_NEAR(m_result.values[i],settings[i],1.0e-6f);
    settings[8] = -1;
    m_result.integer = 99;
    EXPECT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_FOOT_SETTINGS,false,3,settings,name),ComponentStatus::INVALID_ARGUMENT);
    EXPECT_NEAR(chain.maxHipLowering, 0.03f, 1.0e-6f);
    EXPECT_EQ(m_result.integer, 99);
    settings[8]=std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_FOOT_SETTINGS,false,3,settings,name),ComponentStatus::INVALID_ARGUMENT);
    EXPECT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::SET_FOOT_SETTINGS,true,3,settings,name),ComponentStatus::INVALID_ARGUMENT);
    ASSERT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::GET_FOOT_STATE,true,0,{},missing),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer, 0);
    EXPECT_EQ(m_result.values.size(), 6U);
    chain.type=scene::IKSolverType::TwoBone;
    ASSERT_EQ(Run(ComponentOp::SERVICE_IK, IKSolverSelector::GET_FOOT_SETTINGS,true,0,{},name),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer,0);
}

/// @brief Ragdoll simulation settings are fixed only and atomic.
TEST_F(ManagedComponentServicesTest, RagdollSimulationSettingsAreFixedOnlyAndAtomic)
{
    auto& ragdoll=m_object->AddComponent<scene::RagdollComponent>();
    const std::array<float,2> drag{0.5f,3};
    const int original=ragdoll.substeps;
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_SIMULATION,false,24,drag),ComponentStatus::INVALID_SCOPE);
    EXPECT_EQ(ragdoll.substeps,original);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_SIMULATION,false,24,drag,{},true),ComponentStatus::OK);
    EXPECT_EQ(ragdoll.substeps, 24);
    EXPECT_FALSE(ragdoll.allowRest);
    EXPECT_NEAR(ragdoll.angularDrag,3,1.0e-6f);
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_SIMULATION,false,0,drag,{},true),ComponentStatus::INVALID_ARGUMENT);
    EXPECT_EQ(ragdoll.substeps,24);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_SIMULATION,false,140,drag,{},true),ComponentStatus::OK);
    EXPECT_EQ(ragdoll.substeps, 12);
    EXPECT_TRUE(ragdoll.allowRest);
}
/// @brief Ragdoll commands are fixed only and preserve native pending requests.
TEST_F(ManagedComponentServicesTest, RagdollCommandsAreFixedOnlyAndPreserveNativePendingRequests)
{
    auto& ragdoll = m_object->AddComponent<scene::RagdollComponent>();
    const std::array<float, 3> begin{2, 0.4f, 0};
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::BEGIN, false, 0, begin), ComponentStatus::INVALID_SCOPE);
    EXPECT_FALSE(ragdoll.beginRequested);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::BEGIN, false, 0, begin, {}, true), ComponentStatus::OK);
    EXPECT_TRUE(ragdoll.beginRequested);
    EXPECT_FALSE(ragdoll.activeRequested);
    EXPECT_NEAR(ragdoll.activationWeight, 0.4f, testkit::kTolerance);
    const std::array<float, 7> impulse{1, 2, 3, 4, 5, 6, 2};
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::PUSH_AT, false, 0, impulse, {}, true), ComponentStatus::OK);
    ASSERT_EQ(ragdoll.pendingImpulses.size(), 1U);
    EXPECT_VEC3_NEAR(ragdoll.pendingImpulses[0].velocity, math::Vector3(4, 5, 6), testkit::kTolerance);
    scene::Script::SetInPlayMode(false);
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::END, false, 0, {}, {}, true), ComponentStatus::INVALID_SCOPE);
    EXPECT_FALSE(ragdoll.endRequested);
}
/// @brief Body drive overrides are fixed only validated and restorable.
TEST_F(ManagedComponentServicesTest, BodyDriveOverridesAreFixedOnlyValidatedAndRestorable)
{
    auto& ragdoll=m_object->AddComponent<scene::RagdollComponent>();
    ragdoll.runtime.rig=std::make_unique<scene::RagdollRig>();
    scene::RagdollProfile profile;
    profile.definitionsOnly = true;
    scene::RagdollBodyDefinition body;
    body.bone = "Hips";
    body.shape = scene::RagdollBodyShape::SPHERE;
    profile.bodies.push_back(body);
    std::vector<scene::RagdollBonePose> bones(1);
    bones[0].name = "Hips";
    ragdoll.runtime.rig->Build(bones,profile);
    const std::array<std::string,1> name{"Hips"},missing{"Absent"},asset{"guid:abc"};
    const std::array<float,7> settings{5,6,1,1,500,100,1},invalid{5,6,1,1,-1,100,1};
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_BODY_DRIVE,false,3,settings,name),ComponentStatus::INVALID_SCOPE);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_BODY_DRIVE,false,3,settings,name,true),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer,1);
    ASSERT_EQ(ragdoll.runtime.driveOverrides.size(),1U);
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_BODY_DRIVE,false,3,invalid,name,true),ComponentStatus::INVALID_ARGUMENT);
    EXPECT_NEAR(ragdoll.runtime.driveOverrides[0].settings.maxForce,500,1.0e-6f);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_BODY_DRIVE,false,3,settings,missing,true),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer,0);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::CLEAR_BODY_DRIVE,false,0,{},name,true),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer, 1);
    EXPECT_TRUE(ragdoll.runtime.driveOverrides.empty());
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_PHYSICS_ASSET,false,0,{},asset,true),ComponentStatus::OK);
    EXPECT_EQ(ragdoll.physicsAssetPath,"guid:abc");
    const std::array<float,3> surface{0.8f,0.4f,0.1f};
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_SURFACE,false,0,surface,{},true),ComponentStatus::OK);
    EXPECT_NEAR(ragdoll.staticFriction,0.8f,1.0e-6f);
    EXPECT_NEAR(ragdoll.friction,0.4f,1.0e-6f);
}

/// @brief 部位駆動を一括で切り替え、個別上書きの解除と不正要求の原子性を検証する。
TEST_F(ManagedComponentServicesTest, BodyDriveProfileResolvesPartialSettingsAndOverridesAtomically)
{
    auto& ragdoll = m_object->AddComponent<scene::RagdollComponent>();
    ragdoll.runtime.rig = std::make_unique<scene::RagdollRig>();
    auto& rig = *ragdoll.runtime.rig;
    scene::RagdollProfile profile;
    profile.definitionsOnly = true;
    std::vector<scene::RagdollBonePose> bones(2);
    for (std::size_t i = 0; i < bones.size(); ++i) {
        auto& body = profile.bodies.emplace_back();
        body.bone = i == 0 ? "Chest" : "Head";
        body.drive.enabled = true;
        body.drive.angularFrequency = 12.0f;
        body.drive.maxTorque = 60.0f;
        bones[i].name = body.bone;
    }
    rig.Build(bones, profile);
    const std::array<std::string, 2> names{"Chest", "Head"}, missing{"Chest", "Missing"}, duplicate{"Chest", "Chest"};
    const std::array<std::string, 1> chest{"Chest"};
    const std::array<float, 21> apply{0, 40, 0, 0, 0, 32, 0, 1.25f, 0, 0, 0,
        128, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const std::array<float, 11> next{0, 8, 0, 0, 0, 24, 0, 0, 0, 0, 0};
    const std::array<float, 7> manual{0, 40, 1, 2, 0, 90, 1};
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_DRIVE_PROFILE, false, 0, apply, names), ComponentStatus::INVALID_SCOPE);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_DRIVE_PROFILE, false, 0, apply, names, true), ComponentStatus::OK);
    ASSERT_EQ(m_result.integer, 1);
    scene::RagdollBodyDrive drive;
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_TRUE(drive.enabled);
    EXPECT_FLOAT_EQ(drive.angularFrequency, 32.0f);
    EXPECT_FLOAT_EQ(drive.angularDampingRatio, 1.25f);
    EXPECT_FLOAT_EQ(drive.maxTorque, 60.0f);
    ASSERT_TRUE(rig.Controls().BodyDrive("Head", drive));
    EXPECT_FLOAT_EQ(drive.maxTorque, 0.0f);

    auto invalid = apply;
    invalid[5] = 99.0f;
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_DRIVE_PROFILE, false, 0, invalid, missing, true), ComponentStatus::OK);
    EXPECT_EQ(m_result.integer, 0);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_DRIVE_PROFILE, false, 0, invalid, duplicate, true), ComponentStatus::OK);
    EXPECT_EQ(m_result.integer, 0);
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_FLOAT_EQ(drive.angularFrequency, 32.0f);

    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::SET_BODY_DRIVE, false, 1, manual, chest, true), ComponentStatus::OK);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_DRIVE_PROFILE, false, 0, next, chest, true), ComponentStatus::OK);
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_FLOAT_EQ(drive.angularFrequency, 40.0f);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::CLEAR_BODY_DRIVE, false, 0, {}, chest, true), ComponentStatus::OK);
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_FLOAT_EQ(drive.angularFrequency, 24.0f);
    EXPECT_FLOAT_EQ(drive.angularDampingRatio, 1.0f);
    ASSERT_TRUE(rig.Controls().BodyDrive("Head", drive));
    EXPECT_FLOAT_EQ(drive.maxTorque, 60.0f);
}

/// @brief 再指示は固定刻みで補間された現在値から開始する。
TEST_F(ManagedComponentServicesTest, BodyDriveProfileRetargetsFromCurrentFixedStep)
{
    auto& ragdoll = m_object->AddComponent<scene::RagdollComponent>();
    ragdoll.runtime.rig = std::make_unique<scene::RagdollRig>();
    auto& rig = *ragdoll.runtime.rig;
    scene::RagdollProfile profile;
    profile.definitionsOnly = true;
    auto& body = profile.bodies.emplace_back();
    body.bone = "Chest";
    body.drive.enabled = true;
    body.drive.angularFrequency = 12.0f;
    std::vector<scene::RagdollBonePose> bones(1);
    bones.front().name = body.bone;
    rig.Build(bones, profile);
    rig.Capture(bones);
    rig.SetGravity(math::Vector3::ZERO);
    const std::array<std::string, 1> name{"Chest"};
    const std::array<float, 11> first{0.5f, 8, 0, 0, 0, 32, 0, 0, 0, 0, 0};
    const std::array<float, 11> second{0.5f, 8, 0, 0, 0, 4, 0, 0, 0, 0, 0};
    scene::RagdollBodyDrive drive;
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_DRIVE_PROFILE, false, 0, first, name, true), ComponentStatus::OK);
    ASSERT_EQ(m_result.integer, 1);
    for (int i = 0; i < 15; ++i) rig.Step(1.0f / 60.0f);
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_NEAR(drive.angularFrequency, 22.0f, 1.0e-5f);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_DRIVE_PROFILE, false, 0, second, name, true), ComponentStatus::OK);
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_NEAR(drive.angularFrequency, 22.0f, 1.0e-5f);
    for (int i = 0; i < 15; ++i) rig.Step(1.0f / 60.0f);
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_NEAR(drive.angularFrequency, 13.0f, 1.0e-5f);
    for (int i = 0; i < 15; ++i) rig.Step(1.0f / 60.0f);
    ASSERT_TRUE(rig.Controls().BodyDrive("Chest", drive));
    EXPECT_FLOAT_EQ(drive.angularFrequency, 4.0f);
}

/// @brief Body controls validate scope and current target lifetime.
TEST_F(ManagedComponentServicesTest, BodyControlsValidateScopeAndCurrentTargetLifetime)
{
    auto& ragdoll=m_object->AddComponent<scene::RagdollComponent>();
    ragdoll.runtime.rig = std::make_unique<scene::RagdollRig>();
    ragdoll.phase = scene::RagdollPhase::Hold;
    scene::RagdollProfile profile;
    profile.definitionsOnly = true;
    scene::RagdollBodyDefinition body;
    body.bone = "Hand";
    body.mass = 2;
    profile.bodies.push_back(body);
    std::vector<scene::RagdollBonePose> bones(1);
    bones[0].name = "Hand";
    ragdoll.runtime.rig->Build(bones, profile);
    ragdoll.runtime.rig->Capture(bones);
    const std::array<std::string,1> name{"Hand"};
    const std::array<float,3> impulse{2,0,0};
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_BODY_IMPULSE,false,0,impulse,name),ComponentStatus::INVALID_SCOPE);
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_BODY_IMPULSE,true,0,impulse,name,true),ComponentStatus::INVALID_ARGUMENT);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::APPLY_BODY_IMPULSE,false,0,impulse,name,true),ComponentStatus::OK);
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::GET_BODY_STATE,true,0,{},name),ComponentStatus::OK);
    ASSERT_EQ(m_result.values.size(), 15U);
    EXPECT_EQ(m_result.integer & 1, 1);
    EXPECT_NEAR(m_result.values[9], 1, 1.0e-6f);
    auto& object = m_scene.CreateGameObject("Grabbable");
    auto& rb = object.AddComponent<scene::RigidBodyComponent>();
    rb.rigidBody=std::make_unique<physics::RigidBody>();
    const auto lifetime=m_scene.GetComponentLifetime<scene::RigidBodyComponent>(object.GetID());
    std::array<std::string,2> names{"Hand",std::to_string(lifetime)};
    const std::array<float,10> grip{0,0,0,8,1,1000,100,0,0.5f,0.35f};
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::GRAB_BODY,false,0,grip,names,true,&object),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer,1);
    names[1] = "0";
    m_result.integer = 99;
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::GRAB_BODY,false,0,grip,names,true,&object),ComponentStatus::INVALID_ARGUMENT);
    EXPECT_EQ(m_result.integer,99);
    EXPECT_EQ(ragdoll.runtime.rig->Controls().GrabState("Hand").status,physics::XPBDGripStatus::HOLDING);
    object.RemoveComponent<scene::RigidBodyComponent>();
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::GET_GRAB_STATE,true,0,{},name),ComponentStatus::OK);
    EXPECT_EQ(m_result.integer,static_cast<int64_t>(physics::XPBDGripStatus::TARGET_LOST));
    EXPECT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::GET_BODY_CONTACT,true,-1,{},name),ComponentStatus::INVALID_ARGUMENT);
    const std::array<float,2> balance{0.02f,0.5f};
    ASSERT_EQ(Run(ComponentOp::SERVICE_RAGDOLL, RagdollSelector::GET_BALANCE_STATE,true,0,balance),ComponentStatus::OK);
    EXPECT_EQ(m_result.values.size(), 24U);
    EXPECT_EQ(m_result.integer & 1, 1);
}

/// @brief Spring chains reuse native creation force and reset semantics.
TEST_F(ManagedComponentServicesTest, SpringChainsReuseNativeCreationForceAndResetSemantics)
{
    auto& spring = m_object->AddComponent<scene::SpringBoneComponent>();
    const std::array<std::string, 1> root{"Tail"};
    ASSERT_EQ(Run(ComponentOp::SERVICE_SPRING_BONE, SpringBoneSelector::ENSURE_CHAIN, false, 3, {}, root), ComponentStatus::OK);
    ASSERT_EQ(spring.chains.size(), 1U);
    EXPECT_NEAR(spring.chains[0].weight, 0, testkit::kTolerance);
    EXPECT_EQ(spring.chains[0].maxDepth, 3);
    const std::array<float, 4> force{1, 2, 3, 4};
    ASSERT_EQ(Run(ComponentOp::SERVICE_SPRING_BONE, SpringBoneSelector::SET_FORCE, false, 0, force, root), ComponentStatus::OK);
    EXPECT_VEC3_NEAR(spring.chains[0].gravityDirection, math::Vector3(1, 2, 3), testkit::kTolerance);
    EXPECT_NEAR(spring.chains[0].gravityPower, 4, testkit::kTolerance);
    spring.hasLastOwnerPosition = true;
    ASSERT_EQ(Run(ComponentOp::SERVICE_SPRING_BONE, SpringBoneSelector::RESET_ALL, false), ComponentStatus::OK);
    EXPECT_FALSE(spring.hasLastOwnerPosition);
    ASSERT_EQ(Run(ComponentOp::SERVICE_SPRING_BONE, SpringBoneSelector::CLEAR_FORCE, false, 0, {}, root), ComponentStatus::OK);
    EXPECT_NEAR(spring.chains[0].gravityPower, 0, testkit::kTolerance);
}
/// @brief UI tweens expose rotation fill material and stop one channel in edit.
TEST_F(ManagedComponentServicesTest, UiTweensExposeRotationFillMaterialAndStopOneChannelInEdit)
{
    auto& ui = m_object->AddComponent<scene::UIAnimator>();
    scene::Script::SetInPlayMode(false);
    const std::array<float, 3> tween{0, 1, 0.25f};
    const std::array<std::string, 1> property{"Progress"};
    ASSERT_EQ(Run(ComponentOp::SERVICE_UI_ANIMATOR, UIAnimatorSelector::PLAY_ROTATION, false, 14, tween), ComponentStatus::OK);
    ASSERT_EQ(Run(ComponentOp::SERVICE_UI_ANIMATOR, UIAnimatorSelector::PLAY_FILL, false, 0, tween), ComponentStatus::OK);
    ASSERT_EQ(Run(ComponentOp::SERVICE_UI_ANIMATOR, UIAnimatorSelector::PLAY_MATERIAL_FLOAT, false, 0, tween, property), ComponentStatus::OK);
    EXPECT_TRUE(ui.rotationTween.loop);
    EXPECT_TRUE(ui.rotationTween.pingPong);
    EXPECT_EQ(ui.rotationTween.easing, scene::UIEasingType::EaseOut);
    EXPECT_TRUE(ui.fillTween.active);
    EXPECT_TRUE(ui.materialTween.active);
    EXPECT_EQ(ui.materialParam, "Progress");
    ASSERT_EQ(Run(ComponentOp::SERVICE_UI_ANIMATOR, UIAnimatorSelector::STOP_CHANNEL, false, 3), ComponentStatus::OK);
    EXPECT_FALSE(ui.rotationTween.active);
    EXPECT_TRUE(ui.fillTween.active);
    EXPECT_EQ(Run(ComponentOp::SERVICE_UI_ANIMATOR, UIAnimatorSelector::PLAY_MATERIAL_FLOAT, false, 16, tween, property), ComponentStatus::INVALID_ARGUMENT);
}
/// @brief Patrol waypoint outputs and spline restart use real rows.
TEST_F(ManagedComponentServicesTest, PatrolWaypointOutputsAndSplineRestartUseRealRows)
{
    auto& patrol = m_object->AddComponent<scene::NavMeshPatrolComponent>();
    const std::array<float, 5> waypoint{2, 3, 4, 0.5f, 7};
    ASSERT_EQ(Run(ComponentOp::SERVICE_PATROL, NavMeshPatrolSelector::ADD_WAYPOINT, false, 0, waypoint), ComponentStatus::OK);
    ASSERT_EQ(patrol.waypoints.size(), 1U);
    EXPECT_VEC3_NEAR(patrol.waypoints[0], math::Vector3(2, 3, 4), testkit::kTolerance);
    EXPECT_EQ(Run(ComponentOp::SERVICE_PATROL, NavMeshPatrolSelector::GET_WAYPOINT, true, 2), ComponentStatus::OK);
    EXPECT_EQ(m_result.integer, 0);
    EXPECT_TRUE(m_result.values.empty());
    auto& follower = m_object->AddComponent<scene::SplineFollowerComponent>();
    follower.reverse = true;
    auto& curve = m_scene.CreateGameObject("Curve");
    curve.AddComponent<scene::SplineComponent>();
    ASSERT_EQ(Run(ComponentOp::SERVICE_SPLINE_FOLLOWER, SplineFollowerSelector::BIND_SPLINE, false, 0, {}, {}, false, &curve), ComponentStatus::OK);
    EXPECT_EQ(follower.spline.id, curve.GetID());
    ASSERT_EQ(Run(ComponentOp::SERVICE_SPLINE_FOLLOWER, SplineFollowerSelector::PLAY, false, 1), ComponentStatus::OK);
    EXPECT_NEAR(follower.normalizedPosition, 1, testkit::kTolerance);
    const std::array<float, 1> position{-2};
    ASSERT_EQ(Run(ComponentOp::SERVICE_SPLINE_FOLLOWER, SplineFollowerSelector::SET_NORMALIZED_POSITION, false, 0, position), ComponentStatus::OK);
    EXPECT_NEAR(follower.normalizedPosition, 0, testkit::kTolerance);
}
/// @brief Camera controls keep exact priority and native shake clamp.
TEST_F(ManagedComponentServicesTest, CameraControlsKeepExactPriorityAndNativeShakeClamp)
{
    auto& shake = m_object->AddComponent<scene::CameraShakeComponent>();
    const std::array<float, 2> start{-1, 0.5f};
    ASSERT_EQ(Run(ComponentOp::SERVICE_CAMERA_SHAKE, CameraShakeSelector::PLAY, false, INT32_MIN, start), ComponentStatus::OK);
    EXPECT_EQ(shake.seed, INT32_MIN);
    EXPECT_NEAR(shake.amplitude, 0, testkit::kTolerance);
    EXPECT_TRUE(shake.playing);
    auto& camera = m_object->AddComponent<scene::VirtualCameraComponent>();
    ASSERT_EQ(Run(ComponentOp::SERVICE_VIRTUAL_CAMERA, VirtualCameraSelector::SET_PRIORITY, false, INT32_MAX), ComponentStatus::OK);
    EXPECT_EQ(camera.priority, INT32_MAX);
    const std::array<float, 1> fov{200};
    ASSERT_EQ(Run(ComponentOp::SERVICE_VIRTUAL_CAMERA, VirtualCameraSelector::SET_FIELD_OF_VIEW, false, 0, fov), ComponentStatus::OK);
    EXPECT_NEAR(camera.fovY, 179, testkit::kTolerance);
    const std::array<float, 1> invalid{std::numeric_limits<float>::quiet_NaN()};
    EXPECT_EQ(Run(ComponentOp::SERVICE_VIRTUAL_CAMERA, VirtualCameraSelector::SET_FIELD_OF_VIEW, false, 0, invalid), ComponentStatus::INVALID_ARGUMENT);
    EXPECT_NEAR(camera.fovY, 179, testkit::kTolerance);
}
/// @brief Audio send and flow channels preserve all bits and baked read identity.
TEST_F(ManagedComponentServicesTest, AudioSendAndFlowChannelsPreserveAllBitsAndBakedReadIdentity)
{
    auto& audio = m_object->AddComponent<scene::AudioMixerSendComponent>();
    const std::array<float, 1> level{2};
    const std::array<std::string, 1> bus{"SE"};
    ASSERT_EQ(Run(ComponentOp::SERVICE_AUDIO_MIXER_SEND, AudioMixerSendSelector::SET_SEND, false, 0, level, bus), ComponentStatus::OK);
    EXPECT_EQ(audio.busName, "SE");
    EXPECT_NEAR(audio.sendLevel, 1, testkit::kTolerance);
    auto& flow = m_object->AddComponent<scene::FlowField>();
    flow.forces.emplace_back();
    flow.forces[0].fieldType = scene::FlowFieldType::Baked;
    ASSERT_EQ(Run(ComponentOp::SERVICE_FLOW_FIELD, FlowFieldSelector::GET_TYPE, true), ComponentStatus::OK);
    EXPECT_EQ(m_result.integer, 6);
    EXPECT_EQ(Run(ComponentOp::SERVICE_FLOW_FIELD, FlowFieldSelector::SET_TYPE, false, 6), ComponentStatus::INVALID_ARGUMENT);
    EXPECT_EQ(flow.forces[0].fieldType, scene::FlowFieldType::Baked);
    ASSERT_EQ(Run(ComponentOp::SERVICE_FLOW_FIELD, FlowFieldSelector::SET_CHANNELS, false, 0x80000001LL), ComponentStatus::OK);
    EXPECT_EQ(flow.forces[0].channels, 0x80000001U);
    EXPECT_EQ(flow.forces[1].channels, 0x80000001U);
    flow.forces.clear();
    EXPECT_EQ(Run(ComponentOp::SERVICE_FLOW_FIELD, FlowFieldSelector::GET_ENABLED, true), ComponentStatus::NOT_FOUND);
    ASSERT_EQ(Run(ComponentOp::SERVICE_FLOW_FIELD, FlowFieldSelector::GET_FORCE_COUNT, true), ComponentStatus::OK);
    EXPECT_EQ(m_result.integer, 0);
    EXPECT_TRUE(flow.forces.empty());
}
/// @brief Bone recipes stage beyond packet count and commit only once.
TEST_F(ManagedComponentServicesTest, BoneRecipesStageBeyondPacketCountAndCommitOnlyOnce)
{
    auto& ragdoll = m_object->AddComponent<scene::RagdollComponent>();
    ragdoll.rootBoneName = "Original";
    ragdoll.maxDepth = 2;
    const std::array<float, 1> roots{0}, final{1};
    const std::array<std::string, 1> count{"130"};
    ASSERT_EQ(Names(RagdollSelector::BEGIN_ROOT_TRANSFER, 4, roots, count), ComponentStatus::OK);
    const int64_t token = m_result.integer;
    for (int index = 0; index < 130; ++index) {
        const std::array<std::string, 3> chunk{std::to_string(index), "0", "Root" + std::to_string(index)};
        ASSERT_EQ(Names(RagdollSelector::APPEND_ROOT_NAME_CHUNK, token, final, chunk), ComponentStatus::OK);
        EXPECT_EQ(ragdoll.rootBoneName, "Original");
        EXPECT_TRUE(ragdoll.extraRootBones.empty());
    }
    ASSERT_EQ(Names(RagdollSelector::COMMIT_ROOT_TRANSFER, token), ComponentStatus::OK);
    EXPECT_EQ(ragdoll.rootBoneName, "Root0");
    ASSERT_EQ(ragdoll.extraRootBones.size(), 129U);
    EXPECT_EQ(ragdoll.extraRootBones.back(), "Root129");
    EXPECT_EQ(ragdoll.maxDepth, 4);
    const std::array<float, 1> exclusions{1};
    const std::array<std::string, 1> one{"1"};
    ASSERT_EQ(Names(RagdollSelector::BEGIN_ROOT_TRANSFER, 0, exclusions, one), ComponentStatus::OK);
    const int64_t next = m_result.integer;
    const std::array<std::string, 3> wrongOffset{"0", "1", "Hand"};
    EXPECT_EQ(Names(RagdollSelector::APPEND_ROOT_NAME_CHUNK, next, final, wrongOffset), ComponentStatus::INVALID_ARGUMENT);
    EXPECT_TRUE(ragdoll.excludedRootBones.empty());
    ASSERT_EQ(Names(RagdollSelector::BEGIN_ROOT_TRANSFER, 0, exclusions, one), ComponentStatus::OK);
    const int64_t revision = m_result.integer;
    const std::array<std::string, 3> valid{"0", "0", "Hand"};
    ASSERT_EQ(Names(RagdollSelector::APPEND_ROOT_NAME_CHUNK, revision, final, valid), ComponentStatus::OK);
    ragdoll.excludedRootBones = {"External"};
    EXPECT_EQ(Names(RagdollSelector::COMMIT_ROOT_TRANSFER, revision), ComponentStatus::INVALID_SCOPE);
    ASSERT_EQ(ragdoll.excludedRootBones.size(), 1U);
    EXPECT_EQ(ragdoll.excludedRootBones[0], "External");
}
} /// @note namespace fbzz::tests
