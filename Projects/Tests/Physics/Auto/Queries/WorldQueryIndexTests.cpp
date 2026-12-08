/// @file    WorldQueryIndexTests.cpp
/// @brief   空間索引による候補削減と形状変更・同期・再入問い合わせの互換性を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-09
#include <TestKit/TestKit.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/World/World.hpp>
#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace fbzz::tests {
namespace {
class QuerySphere final : public physics::SphereCollider {
public:
    explicit QuerySphere(float radius) : SphereCollider(radius) {}
    physics::AABB GetAABB() const override
    {
        ++m_boundsReads;
        return SphereCollider::GetAABB();
    }
    physics::ColliderType GetType() const override
    {
        ++m_shapeTests;
        return physics::ColliderType::SPHERE;
    }
    mutable size_t m_shapeTests = 0;
    mutable size_t m_boundsReads = 0;
};

class WorldQueryIndexTest : public testkit::Fixture {
protected:
    physics::World m_world;
    std::vector<std::unique_ptr<QuerySphere>> m_shapes;

    void SetUp() override
    {
        Fixture::SetUp();
        EXPECT_TRUE(m_world.Query().OverlapSphere({}, 1).empty());
    }

    QuerySphere& Add(const math::Vector3& position)
    {
        auto shape = std::make_unique<QuerySphere>(1.0f);
        shape->Update(position, math::Quaternion::Identity());
        m_shapes.push_back(std::move(shape));
        return *m_shapes.back();
    }

    void Sync()
    {
        m_world.BeginSceneSync();
        for (const auto& shape : m_shapes) {
            physics::ColliderInstance instance;
            instance.collider = shape.get();
            m_world.Registry().SyncCollider({}, instance);
        }
        m_world.EndSceneSync();
        for (const auto& shape : m_shapes) shape->m_shapeTests = 0;
    }

    void DistantShapes()
    {
        for (int i = 0; i < 63; ++i) Add({50.0f + i * 4.0f, 0.0f, 10.0f});
    }

    size_t ShapeTests() const
    {
        size_t count = 0;
        for (const auto& shape : m_shapes) count += shape->m_shapeTests;
        return count;
    }
};

/// @brief Prunes distant shapes for all four query families.
TEST_F(WorldQueryIndexTest, PrunesDistantShapesForAllFourQueryFamilies)
{
    auto& target = Add({0, 0, 10});
    DistantShapes();
    Sync();
    physics::RaycastHit hit;
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &target);
    EXPECT_NEAR(hit.distance, 9, testkit::kTolerance);
    const auto all = m_world.Query().RaycastAll({}, math::Vector3::FORWARD, 20);
    ASSERT_EQ(all.size(), 1u);
    ASSERT_TRUE(m_world.Query().SphereCast({}, 1, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &target);
    EXPECT_NEAR(hit.distance, 8, testkit::kTolerance);
    const auto overlaps = m_world.Query().OverlapSphere({0, 0, 10}, 1);
    ASSERT_EQ(overlaps.size(), 1u);
    EXPECT_EQ(overlaps[0]->collider, &target);
    EXPECT_LE(ShapeTests(), 4u);
}

/// @brief Finds every hit and preserves nearest registration tie.
TEST_F(WorldQueryIndexTest, FindsEveryHitAndPreservesNearestRegistrationTie)
{
    auto& first = Add({0, 0, 10});
    auto& tied = Add({0, 0, 10});
    auto& near = Add({0, 0, 5});
    DistantShapes();
    Sync();
    physics::RaycastHit hit;
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &near);
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit,
        [&near](const auto& instance) { return instance.collider != &near; }));
    EXPECT_EQ(hit.collider, &first);
    const auto all = m_world.Query().RaycastAll({}, math::Vector3::FORWARD, 20);
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].collider, &near);
    EXPECT_NEAR(all[1].distance, 9, testkit::kTolerance);
    EXPECT_NEAR(all[2].distance, 9, testkit::kTolerance);
    ASSERT_TRUE(m_world.Query().SphereCast({}, 1, math::Vector3::FORWARD, 20, hit,
        [&near](const auto& instance) { return instance.collider != &near; }));
    EXPECT_EQ(hit.collider, &first);
    EXPECT_NE(hit.collider, &tied);
}

/// @brief Observes direct shape movement and radius changes without an extra step.
TEST_F(WorldQueryIndexTest, ObservesDirectShapeMovementAndRadiusChangesWithoutAnExtraStep)
{
    auto& target = Add({30, 0, 10});
    DistantShapes();
    Sync();
    physics::RaycastHit hit;
    EXPECT_FALSE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    target.Update({0, 0, 10}, math::Quaternion::Identity());
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &target);
    target.m_radius = 3;
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_NEAR(hit.distance, 7, testkit::kTolerance);
    EXPECT_EQ(m_world.Query().OverlapSphere({0, 0, 6}, 1).size(), 1u);
    Sync();
    ASSERT_TRUE(m_world.Query().SphereCast({}, 1, math::Vector3::FORWARD, 20, hit));
    EXPECT_NEAR(hit.distance, 6, testkit::kTolerance);
    EXPECT_EQ(target.m_shapeTests, 1u);
}

/// @brief Sphere cast batch checks bounds once and accepts changes before the batch.
TEST_F(WorldQueryIndexTest, SphereCastBatchChecksBoundsOnceAndAcceptsChangesBeforeTheBatch)
{
    auto& target = Add({0, 0, 10});
    DistantShapes();
    Sync();
    auto& distant = *m_shapes.back();
    distant.m_boundsReads = 0;
    physics::RaycastHit hit;
    {
        const auto batch = m_world.Query().PrepareSphereCasts();
        ASSERT_TRUE(batch.Cast({}, 1, math::Vector3::FORWARD, 20, hit));
        EXPECT_EQ(hit.collider, &target);
        EXPECT_FALSE(batch.Cast({}, 1, -math::Vector3::FORWARD, 20, hit));
        EXPECT_EQ(distant.m_boundsReads, 1u);
    }
    target.Update({0, 0, -10}, math::Quaternion::Identity());
    const auto batch = m_world.Query().PrepareSphereCasts();
    ASSERT_TRUE(batch.Cast({}, 1, -math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &target);
}

TEST_F(WorldQueryIndexTest, SphereCastBatchReusesFallbackAfterBoundsChange)
{
    auto& forwardTarget = Add({0, 0, 10});
    DistantShapes();
    Sync();
    auto& distantProbe = *m_shapes[1];
    auto& movedTarget = *m_shapes.back();
    movedTarget.Update({0, 0, -10}, math::Quaternion::Identity());
    distantProbe.m_boundsReads = 0;

    const auto batch = m_world.Query().PrepareSphereCasts();
    ASSERT_EQ(distantProbe.m_boundsReads, 1u);
    const auto filter = [&forwardTarget, &movedTarget](const auto& instance) {
        return instance.collider == &forwardTarget || instance.collider == &movedTarget;
    };
    physics::RaycastHit hit;
    ASSERT_TRUE(batch.Cast({}, 1, math::Vector3::FORWARD, 20, hit, filter));
    EXPECT_EQ(hit.collider, &forwardTarget);
    ASSERT_TRUE(batch.Cast({}, 1, -math::Vector3::FORWARD, 20, hit, filter));
    EXPECT_EQ(hit.collider, &movedTarget);
    EXPECT_EQ(distantProbe.m_boundsReads, 1u);
}

/// @brief Refits moved shapes and removes unregistered shapes.
TEST_F(WorldQueryIndexTest, RefitsMovedShapesAndRemovesUnregisteredShapes)
{
    auto& target = Add({0, 0, 10});
    DistantShapes();
    Sync();
    physics::RaycastHit hit;
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    target.Update({0, 0, -10}, math::Quaternion::Identity());
    Sync();
    EXPECT_FALSE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    ASSERT_TRUE(m_world.Query().Raycast({}, -math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &target);
    m_world.BeginSceneSync();
    m_world.EndSceneSync();
    EXPECT_FALSE(m_world.Query().Raycast({}, -math::Vector3::FORWARD, 20, hit));
    EXPECT_TRUE(m_world.Query().OverlapSphere({}, 100).empty());
    Sync();
    ASSERT_TRUE(m_world.Query().Raycast({}, -math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &target);
}

/// @brief Allows nested queries inside a filter without losing candidates.
TEST_F(WorldQueryIndexTest, AllowsNestedQueriesInsideAFilterWithoutLosingCandidates)
{
    Add({0, 0, 5});
    Add({0, 0, 10});
    DistantShapes();
    Sync();
    size_t nestedCalls = 0;
    const auto all = m_world.Query().RaycastAll({}, math::Vector3::FORWARD, 20, [this, &nestedCalls](const auto&) {
        const auto overlaps = m_world.Query().OverlapSphere({0, 0, 5}, 1);
        EXPECT_EQ(overlaps.size(), 1u);
        ++nestedCalls;
        return true;
    });
    EXPECT_EQ(all.size(), 2u);
    EXPECT_EQ(nestedCalls, 2u);
}

/// @brief Keeps infinite distance and exact boundary hits.
TEST_F(WorldQueryIndexTest, KeepsInfiniteDistanceAndExactBoundaryHits)
{
    auto& target = Add({0, 0, 10});
    DistantShapes();
    Sync();
    physics::RaycastHit hit;
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, std::numeric_limits<float>::infinity(), hit));
    EXPECT_EQ(hit.collider, &target);
    EXPECT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 9, hit));
    EXPECT_FALSE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 8, hit));
    EXPECT_EQ(m_world.Query().OverlapSphere({0, 0, 8}, 1).size(), 1u);
}
} /// @note namespace
/// @brief Retires destroyed indexed shapes before filters and every query family.
TEST_F(WorldQueryIndexTest, RetiresDestroyedIndexedShapesBeforeFiltersAndEveryQueryFamily)
{
    auto* removed = &Add({0, 0, 10});
    auto& survivor = Add({0, 0, 15});
    DistantShapes();
    Sync();
    m_shapes.erase(m_shapes.begin());
    const auto liveOnly = [removed](const auto& instance) {
        EXPECT_NE(instance.collider, removed);
        return true;
    };
    physics::RaycastHit hit;
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit, liveOnly));
    EXPECT_EQ(hit.collider, &survivor);
    const auto all = m_world.Query().RaycastAll({}, math::Vector3::FORWARD, 20);
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all[0].collider, &survivor);
    ASSERT_TRUE(m_world.Query().SphereCast({}, 1, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &survivor);
    EXPECT_TRUE(m_world.Query().OverlapSphere({0, 0, 10}, 1).empty());
    m_world.Step(0);
    EXPECT_TRUE(m_world.Query().OverlapSphere({0, 0, 10}, 1).empty());
}

/// @brief Reused shape address requires a new registration generation.
TEST_F(WorldQueryIndexTest, ReusedShapeAddressRequiresANewRegistrationGeneration)
{
    std::optional<physics::SphereCollider> shape(std::in_place, 1.0f);
    shape->Update({0, 0, 10}, math::Quaternion::Identity());
    DistantShapes();
    m_world.BeginSceneSync();
    const auto first = m_world.Registry().SyncCollider({}, {&*shape});
    for (const auto& far : m_shapes) m_world.Registry().SyncCollider({}, {far.get()});
    m_world.EndSceneSync();
    m_world.BeginSceneSync();
    shape.reset();
    shape.emplace(1.0f);
    shape->Update({0, 0, 10}, math::Quaternion::Identity());

    physics::RaycastHit hit;
    EXPECT_FALSE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_TRUE(m_world.Query().RaycastAll({}, math::Vector3::FORWARD, 20).empty());
    EXPECT_FALSE(m_world.Query().SphereCast({}, 1, math::Vector3::FORWARD, 20, hit));
    EXPECT_TRUE(m_world.Query().OverlapSphere({0, 0, 10}, 1).empty());

    const auto replacement = m_world.Registry().SyncCollider(first, {&*shape});
    m_world.EndSceneSync();
    EXPECT_EQ(replacement.slot, first.slot);
    EXPECT_NE(replacement.generation, first.generation);
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &*shape);
}

/// @brief Copies do not keep the original registration alive across world moves.
TEST_F(WorldQueryIndexTest, CopiesDoNotKeepTheOriginalRegistrationAliveAcrossWorldMoves)
{
    auto& original = Add({0, 0, 10});
    physics::SphereCollider copy(original);
    DistantShapes();
    Sync();
    physics::World moved = std::move(m_world);
    m_shapes.erase(m_shapes.begin());

    physics::RaycastHit hit;
    EXPECT_FALSE(moved.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    moved.BeginSceneSync();
    moved.Registry().SyncCollider({}, {&copy});
    moved.EndSceneSync();
    ASSERT_TRUE(moved.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.collider, &copy);
}

/// @brief Destroyed body retires its shape and constraint before the next step.
TEST_F(WorldQueryIndexTest, DestroyedBodyRetiresItsShapeAndConstraintBeforeTheNextStep)
{
    auto body = std::make_unique<physics::RigidBody>();
    body->m_useGravity = false;
    auto& shape = Add({0, 0, 10});
    DistantShapes();
    m_world.BeginSceneSync();
    m_world.Registry().SyncBody({}, body.get());
    m_world.Registry().SyncCollider({}, {&shape, body.get()});
    for (size_t index = 1; index < m_shapes.size(); ++index) m_world.Registry().SyncCollider({}, {m_shapes[index].get()});
    m_world.EndSceneSync();
    auto constraint = std::make_unique<physics::DistanceConstraint>(body.get(), nullptr, 1.0f);
    m_world.Registry().AddConstraint(std::move(constraint));
    body.reset();

    physics::RaycastHit hit;
    EXPECT_FALSE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    m_world.Step(0.01f);
    EXPECT_TRUE(m_world.Registry().GetConstraints().empty());
    EXPECT_TRUE(m_world.Query().OverlapSphere({0, 0, 10}, 1).empty());
}

TEST_F(WorldQueryIndexTest, SyncBodyWithLostHandleRetiresPriorOccupantAndItsConstraint)
{
    std::optional<physics::RigidBody> body(std::in_place);
    auto& shape = Add({0, 0, 10});
    m_world.BeginSceneSync();
    const auto oldBodyHandle = m_world.Registry().SyncBody({}, &*body);
    const auto oldColliderHandle = m_world.Registry().SyncCollider({}, {&shape, &*body});
    const auto oldConstraintHandle = m_world.Registry().SyncConstraint({},
        std::make_unique<physics::DistanceConstraint>(&*body, nullptr, 1.0f));
    m_world.EndSceneSync();

    m_world.BeginSceneSync();
    body.reset();
    body.emplace();
    const auto newBodyHandle = m_world.Registry().SyncBody({}, &*body);
    EXPECT_EQ(newBodyHandle.slot, oldBodyHandle.slot);
    EXPECT_NE(newBodyHandle.generation, oldBodyHandle.generation);
    EXPECT_FALSE(m_world.Registry().KeepConstraint(oldConstraintHandle));
    EXPECT_TRUE(m_world.Registry().GetConstraints().empty());

    const auto newColliderHandle = m_world.Registry().SyncCollider(oldColliderHandle, {&shape, &*body});
    m_world.EndSceneSync();
    EXPECT_EQ(newColliderHandle.slot, oldColliderHandle.slot);
    EXPECT_NE(newColliderHandle.generation, oldColliderHandle.generation);
    physics::RaycastHit hit;
    ASSERT_TRUE(m_world.Query().Raycast({}, math::Vector3::FORWARD, 20, hit));
    EXPECT_EQ(hit.body, &*body);
}

} /// @note namespace fbzz::tests
