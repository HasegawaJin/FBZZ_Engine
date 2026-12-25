/// @file    ManagedObjectControlsTests.cpp
/// @brief   Component 制御と深い階層・Prefab 部位の全件検索を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Systems/Gameplay/LifetimeSystem.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Physics/World/World.hpp>
#include "../../../../../Engine/src/Scene/Managed/Objects/ManagedObjectControls.hpp"
#include "../../../../../Engine/src/Scene/Managed/Objects/ManagedObjectRegistry.hpp"
#include <string>
#include <utility>
#include <vector>
#include <limits>
#include <functional>

namespace fbzz::tests {
using Controls = scene::managed_detail::ManagedObjectControls;
using Status = scene::ManagedBridgeStatus;
class ManagedObjectControlsTest : public testkit::EngineFixture {
protected:
    scene::Scene m_scene;
};
namespace {
} /// @note namespace

/// @brief Writes active layer name tag and rejects invalid values.
TEST_F(ManagedObjectControlsTest, WritesActiveLayerNameTagAndRejectsInvalidValues)
{
    auto& object = m_scene.CreateGameObject("Original");
    EXPECT_EQ(Controls::Write(object, 0, 0, ""), Status::OK);
    EXPECT_FALSE(object.activeSelf());
    EXPECT_EQ(Controls::Write(object, 2, 31, ""), Status::OK);
    EXPECT_EQ(Controls::Write(object, 2, 32, ""), Status::INVALID_ARGUMENT);
    EXPECT_EQ(object.layer, 31);
    EXPECT_EQ(Controls::Write(object, 3, 0, "Renamed"), Status::OK);
    EXPECT_EQ(Controls::Write(object, 3, 0, ""), Status::INVALID_ARGUMENT);
    EXPECT_EQ(object.name, "Renamed");
    EXPECT_EQ(Controls::Write(object, 4, 0, "Enemy"), Status::OK);
    EXPECT_EQ(object.tag, "Enemy");
    scene::ManagedBridgeReply reply;
    std::string text;
    EXPECT_EQ(Controls::Read(object, 4, reply, text), Status::OK);
    EXPECT_EQ(text, "Enemy");
}

/// @brief Native component add is idempotent and permanent components cannot be removed.
TEST_F(ManagedObjectControlsTest, NativeComponentAddIsIdempotentAndPermanentComponentsCannotBeRemoved)
{
    auto& object = m_scene.CreateGameObject();
    bool exists = false;
    EXPECT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_READ, exists), Status::OK);
    EXPECT_FALSE(exists);
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists), Status::OK);
    auto* original = object.GetComponent<scene::RigidBodyComponent>();
    ASSERT_NE(original, nullptr);
    ASSERT_NE(original->rigidBody, nullptr);
    physics::RigidBody* originalBody = original->rigidBody.get();
    EXPECT_VEC3_NEAR(originalBody->GetPosition(), object.transform.worldPosition, testkit::kTolerance);
    EXPECT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists), Status::OK);
    EXPECT_EQ(object.GetComponent<scene::RigidBodyComponent>(), original);
    EXPECT_EQ(original->rigidBody.get(), originalBody);
    EXPECT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_REMOVE, exists), Status::OK);
    EXPECT_TRUE(exists);
    EXPECT_NE(object.GetComponent<scene::RigidBodyComponent>(), nullptr);
    Controls::FlushScriptRemovals(m_scene);
    EXPECT_EQ(object.GetComponent<scene::RigidBodyComponent>(), nullptr);
    EXPECT_EQ(Controls::Component(object, 0, scene::ManagedBridgeOp::COMPONENT_REMOVE, exists), Status::UNSUPPORTED);
    EXPECT_EQ(Controls::Component(object, 7, scene::ManagedBridgeOp::COMPONENT_ADD, exists), Status::UNSUPPORTED);
    object.transform.SetWorldPosition({std::numeric_limits<float>::infinity(), object.transform.worldPosition.y, object.transform.worldPosition.z});
    EXPECT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists), Status::INVALID_ARGUMENT);
    EXPECT_EQ(object.GetComponent<scene::RigidBodyComponent>(), nullptr);
}

/// @brief Pending removal has no lifetime and cannot be cancelled by add.
TEST_F(ManagedObjectControlsTest, PendingRemovalHasNoLifetimeAndCannotBeCancelledByAdd)
{
    auto& object = m_scene.CreateGameObject();
    bool exists = false;
    uint64_t first = 0;
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists, &first), Status::OK);
    ASSERT_NE(first, 0U);
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_REMOVE, exists), Status::OK);
    uint64_t pending = 99;
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_READ, exists, &pending), Status::OK);
    EXPECT_FALSE(exists);
    EXPECT_EQ(pending, 0U);
    EXPECT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists), Status::INVALID_ARGUMENT);
    ASSERT_NE(object.GetComponent<scene::RigidBodyComponent>(), nullptr);
    Controls::FlushScriptRemovals(m_scene);
    uint64_t replacement = 0;
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists, &replacement), Status::OK);
    EXPECT_NE(replacement, first);
    EXPECT_NE(replacement, 0U);
}

/// @brief 削除の要求は何度でも受け付け、Cleanup の前にシーンごと移されても失われない。
TEST_F(ManagedObjectControlsTest, PendingRemovalIsAcceptedAgainAndFollowsItsMovedScene)
{
    auto& object = m_scene.CreateGameObject();
    const auto entity = object.GetID();
    bool exists = false;
    for (int round = 0; round < 2; ++round) {
        ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists), Status::OK);
        Controls::FlushScriptRemovals(m_scene);
        ASSERT_NE(m_scene.GetComponent<scene::RigidBodyComponent>(entity), nullptr);
        ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_REMOVE, exists), Status::OK);
        Controls::FlushScriptRemovals(m_scene);
        EXPECT_EQ(m_scene.GetComponent<scene::RigidBodyComponent>(entity), nullptr);
    }

    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists), Status::OK);
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_REMOVE, exists), Status::OK);
    scene::Scene moved;
    moved = std::move(m_scene);
    Controls::FlushScriptRemovals(moved);
    EXPECT_EQ(moved.GetComponent<scene::RigidBodyComponent>(entity), nullptr);
}

/// @brief Authored rigid body row keeps its birth across physics initialization.
TEST_F(ManagedObjectControlsTest, AuthoredRigidBodyRowKeepsItsBirthAcrossPhysicsInitialization)
{
    auto& object = m_scene.CreateGameObject();
    auto& body = object.AddComponent<scene::RigidBodyComponent>();
    ASSERT_EQ(body.rigidBody, nullptr);
    const auto birth = m_scene.GetComponentLifetime<scene::RigidBodyComponent>(object.GetID());
    bool exists = false;
    uint64_t observed = 0;
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_READ, exists, &observed), Status::OK);
    EXPECT_TRUE(exists);
    EXPECT_EQ(observed, birth);
    EXPECT_NE(observed, 0U);
    ASSERT_EQ(Controls::Component(object, 1, scene::ManagedBridgeOp::COMPONENT_ADD, exists, &observed), Status::OK);
    ASSERT_NE(object.GetComponent<scene::RigidBodyComponent>()->rigidBody, nullptr);
    EXPECT_EQ(observed, birth);
}

/// @brief Object registry keeps stable tokens and retires changed identity.
TEST_F(ManagedObjectControlsTest, ObjectRegistryKeepsStableTokensAndRetiresChangedIdentity)
{
    scene::managed_detail::ManagedObjectRegistry registry;
    std::vector<uint64_t> tokens;
    std::vector<scene::GameObject*> objects;
    for (int index = 0; index < 128; ++index) {
        auto& object = m_scene.CreateGameObject();
        objects.push_back(&object);
        tokens.push_back(registry.Register(m_scene, object));
    }
    for (size_t index = 0; index < objects.size(); ++index) {
        EXPECT_EQ(registry.Register(m_scene, *objects[index]), tokens[index]);
        EXPECT_EQ(registry.Resolve(m_scene, tokens[index]), objects[index]);
    }
    EXPECT_EQ(registry.Count(), 128U);
    objects[0]->instanceId += "-changed";
    EXPECT_NE(registry.Register(m_scene, *objects[0]), tokens[0]);
    EXPECT_EQ(registry.Find(tokens[0]), nullptr);
    EXPECT_EQ(registry.Count(), 128U);
    registry.RetireScene(m_scene);
    EXPECT_EQ(registry.Count(), 0U);
}

/// @brief 最近引いた記録の近道で枠を取り合う token も、それぞれの個体を返す。
TEST_F(ManagedObjectControlsTest, ObjectRegistryResolvesTokensThatShareALookupSlot)
{
    // token は連番。登録する数を枠の数 (1024) の 2 倍にして、同じ枠を使う組を作る。
    constexpr size_t OBJECT_COUNT = 2048;
    scene::managed_detail::ManagedObjectRegistry registry;
    std::vector<uint64_t> tokens;
    std::vector<scene::GameObject*> objects;
    for (size_t index = 0; index < OBJECT_COUNT; ++index) {
        auto& object = m_scene.CreateGameObject();
        objects.push_back(&object);
        tokens.push_back(registry.Register(m_scene, object));
    }
    for (int round = 0; round < 2; ++round) {
        for (size_t index = 0; index < OBJECT_COUNT / 2; ++index) {
            EXPECT_EQ(registry.Resolve(m_scene, tokens[index]), objects[index]);
            EXPECT_EQ(registry.Resolve(m_scene, tokens[index + OBJECT_COUNT / 2]), objects[index + OBJECT_COUNT / 2]);
        }
    }
    EXPECT_EQ(registry.Find(0), nullptr);
}

/// @brief 引いたばかりの token でも、記録を消した後は何も返さない。
TEST_F(ManagedObjectControlsTest, ObjectRegistryForgetsResolvedTokensOnEveryRetirement)
{
    scene::managed_detail::ManagedObjectRegistry registry;
    auto& object = m_scene.CreateGameObject();
    const auto registerAndResolve = [&] {
        const uint64_t token = registry.Register(m_scene, object);
        EXPECT_EQ(registry.Resolve(m_scene, token), &object);
        return token;
    };

    // 長さを変えずに 1 文字だけ違う UUID へ書き換える。
    const uint64_t original = registerAndResolve();
    object.instanceId.back() = object.instanceId.back() == '0' ? '1' : '0';
    EXPECT_EQ(registry.Resolve(m_scene, original), nullptr);
    const uint64_t changed = registerAndResolve();
    EXPECT_NE(changed, original);
    EXPECT_EQ(registry.Find(original), nullptr);

    registry.RetireObject(m_scene, object.GetID());
    EXPECT_EQ(registry.Find(changed), nullptr);

    const uint64_t beforeScene = registerAndResolve();
    registry.RetireScene(m_scene);
    EXPECT_EQ(registry.Find(beforeScene), nullptr);

    const uint64_t beforeClear = registerAndResolve();
    registry.Clear();
    EXPECT_EQ(registry.Find(beforeClear), nullptr);
}

/// @brief 標準の長さの UUID も、手で書き換えた別の長さの UUID も、写したときと同じかを答える。
TEST_F(ManagedObjectControlsTest, ObjectGuidComparesStandardAndCustomLengths)
{
    using Guid = scene::managed_detail::ManagedObjectGuid;
    const std::string standard = "01234567-89ab-cdef-0123-456789abcdef";
    std::string sameLength = standard;
    sameLength.back() = '0';
    EXPECT_TRUE(Guid(standard).Matches(standard));
    EXPECT_FALSE(Guid(standard).Matches(sameLength));
    EXPECT_FALSE(Guid(standard).Matches(standard + "0"));
    EXPECT_FALSE(Guid(standard).Matches(""));
    EXPECT_TRUE(Guid("custom").Matches("custom"));
    EXPECT_FALSE(Guid("custom").Matches("costum"));
    EXPECT_FALSE(Guid("custom").Matches(standard));
    EXPECT_TRUE(Guid("").Matches(""));
}

/// @brief Object registry never reuses cleared or destroyed tokens.
TEST_F(ManagedObjectControlsTest, ObjectRegistryNeverReusesClearedOrDestroyedTokens)
{
    scene::managed_detail::ManagedObjectRegistry registry;
    auto& first = m_scene.CreateGameObject();
    const auto entity = first.GetID();
    const auto guid = first.instanceId;
    const uint64_t token = registry.Register(m_scene, first);
    registry.RetireObject(m_scene, entity);
    ASSERT_TRUE(m_scene.DestroyGameObject(entity));
    m_scene.FlushDestroyQueue(0.0f);
    auto& second = m_scene.CreateGameObject();
    second.instanceId = guid;
    EXPECT_NE(second.GetID(), entity);
    EXPECT_EQ(registry.Resolve(m_scene, token), nullptr);
    const uint64_t replacement = registry.Register(m_scene, second);
    EXPECT_NE(replacement, token);
    EXPECT_EQ(registry.Count(), 1U);
    registry.Clear();
    EXPECT_NE(registry.Register(m_scene, second), replacement);
    m_scene.Clear();
    auto& third = m_scene.CreateGameObject();
    third.instanceId = guid;
    EXPECT_EQ(registry.Resolve(m_scene, replacement), nullptr);
    EXPECT_NE(registry.Register(m_scene, third), replacement);
    EXPECT_EQ(registry.Count(), 1U);
}

/// @brief Deep traversal excludes root and keeps prefab instances separate.
TEST_F(ManagedObjectControlsTest, DeepTraversalExcludesRootAndKeepsPrefabInstancesSeparate)
{
    auto& root = m_scene.CreateGameObject("Root");
    scene::GameObject* parent = &root;
    for (int index = 0; index < 1024; ++index) {
        auto& child = m_scene.CreateGameObject("Part");
        child.SetParent(*parent);
        parent = &child;
        child.tag = "Enemy";
        child.prefabSourceId = "source-child";
    }
    auto& other = m_scene.CreateGameObject("OtherRoot");
    auto& otherPart = m_scene.CreateGameObject("Part");
    otherPart.prefabSourceId = "source-child";
    otherPart.SetParent(other);
    std::vector<scene::GameObject*> result;
    ASSERT_EQ(Controls::Query(m_scene, &root, 2, {"", "", "", true}, result), Status::OK);
    ASSERT_EQ(result.size(), 1024);
    EXPECT_EQ(result.back(), parent);
    ASSERT_EQ(Controls::Query(m_scene, &root, 1, {"", "", "", true}, result), Status::OK);
    EXPECT_EQ(result.size(), 1);
    ASSERT_EQ(Controls::Query(m_scene, &root, 3, {"", "Enemy", "source-child", true}, result), Status::OK);
    EXPECT_EQ(result.size(), 1024);
    root.SetActive(false);
    ASSERT_EQ(Controls::Query(m_scene, parent, 3, {"", "", "", false}, result), Status::OK);
    EXPECT_TRUE(result.empty());
    ASSERT_EQ(Controls::Query(m_scene, &root, 3, {"", "", "", true}, result), Status::OK);
    EXPECT_EQ(result.size(), 1025);
}

/// @brief Scene search returns all beyond editor page limit in hierarchy order.
TEST_F(ManagedObjectControlsTest, SceneSearchReturnsAllBeyondEditorPageLimitInHierarchyOrder)
{
    auto& root = m_scene.CreateGameObject("Root");
    auto& first = m_scene.CreateGameObject("Enemy");
    first.SetParent(root);
    auto& last = m_scene.CreateGameObject("Enemy");
    last.SetParent(root);
    for (int index = 0; index < 1000; ++index) m_scene.CreateGameObject("Enemy");
    std::vector<scene::GameObject*> result;
    ASSERT_EQ(Controls::Query(m_scene, nullptr, 0, {"Enemy", "", "", true}, result), Status::OK);
    ASSERT_EQ(result.size(), 1002);
    EXPECT_EQ(result[0], &first);
    EXPECT_EQ(result[1], &last);
}

/// @brief Reparent rejects cycles and overflow before changing hierarchy or transforms.
TEST_F(ManagedObjectControlsTest, ReparentRejectsCyclesAndOverflowBeforeChangingHierarchyOrTransforms)
{
    auto& root = m_scene.CreateGameObject("Root");
    auto& child = m_scene.CreateGameObject("Child");
    child.SetParent(root);
    auto& target = m_scene.CreateGameObject("Target");
    target.transform.position = {2, 0, 0};
    root.transform.worldScale = {std::numeric_limits<float>::max(), 1, 1};
    const auto before = target.transform;
    EXPECT_FALSE(Controls::SetParent(target, &root));
    EXPECT_EQ(target.GetParent(), nullptr);
    EXPECT_VEC3_NEAR(target.transform.worldPosition, before.worldPosition, testkit::kTolerance);
    EXPECT_FALSE(Controls::SetParent(root, &child));
    EXPECT_EQ(child.GetParent(), &root);
    root.transform.worldScale = math::Vector3::ONE;
    EXPECT_TRUE(Controls::SetParent(target, &root));
    EXPECT_EQ(target.GetParent(), &root);
    EXPECT_VEC3_NEAR(target.transform.position, before.position, testkit::kTolerance);
}
} /// @note namespace fbzz::tests
