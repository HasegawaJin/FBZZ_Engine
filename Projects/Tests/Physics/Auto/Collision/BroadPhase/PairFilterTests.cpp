/// @file    PairFilterTests.cpp
/// @brief   位置を見る前に組を外す規則と、判定できる形の組、診断用の接触点を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>

#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Physics/Collision/BroadPhase/PairFilter.hpp>
#include <Physics/Collision/NarrowPhase/PhysicsSolver.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <Physics/World/World.hpp>

namespace fbzz::tests {
namespace {

/// @brief 動く剛体と休止している剛体を 1 つずつ用意する。
class PairFilterTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        Fixture::SetUp();
        m_moving.SetMass(1.0f);
        m_resting.Sleep();
        m_a.collider = &m_shapeA;
        m_b.collider = &m_shapeB;
    }

    physics::PairFilterResult Filter() const { return physics::FilterCollisionPair(m_a, m_b, m_layers); }

    physics::SphereCollider m_shapeA{0.5f}; ///< 1 番目の形。
    physics::SphereCollider m_shapeB{0.5f}; ///< 2 番目の形。
    physics::RigidBody m_moving; ///< 動く剛体。
    physics::RigidBody m_resting; ///< 休止している剛体。
    physics::ColliderInstance m_a; ///< 1 番目の登録。
    physics::ColliderInstance m_b; ///< 2 番目の登録。
    std::function<bool(int, int)> m_layers; ///< レイヤーの組を通すか。空なら全て通す。
};

} // namespace

/// @brief 片方だけでも動くなら判定する。
TEST_F(PairFilterTest, TestsAMovingBodyAgainstAShapeWithoutABody)
{
    m_a.body = &m_moving;

    EXPECT_EQ(Filter(), physics::PairFilterResult::TEST);
}

/// @brief 休止した剛体と、剛体の無い形の組は判定しない。片方がトリガーなら、重なりを知らせるために判定する。
TEST_F(PairFilterTest, SkipsTwoShapesAtRestUnlessOneIsATrigger)
{
    m_a.body = &m_resting;
    EXPECT_EQ(Filter(), physics::PairFilterResult::BOTH_AT_REST);

    m_b.isTrigger = true;
    EXPECT_EQ(Filter(), physics::PairFilterResult::TEST);
}

/// @brief レイヤーの設定は、ほかの理由より先に効く。
TEST_F(PairFilterTest, ReportsIgnoredLayersBeforeAnyOtherReason)
{
    m_a.body = &m_moving;
    m_b.body = &m_moving;
    EXPECT_EQ(Filter(), physics::PairFilterResult::SAME_BODY);

    m_layers = [](int, int) { return false; };
    EXPECT_EQ(Filter(), physics::PairFilterResult::LAYERS_IGNORED);
}

/// @brief 動かさない面同士の形は詳細判定を持たない。引数の順は結果に影響しない。
TEST_F(PairFilterTest, OnlySurfacePairsLackAPairTest)
{
    using Type = physics::ColliderType;

    EXPECT_TRUE(physics::PhysicsSolver::HasPairTest(Type::OBB, Type::TRIANGLE_MESH));
    EXPECT_TRUE(physics::PhysicsSolver::HasPairTest(Type::TRIANGLE_MESH, Type::OBB));
    EXPECT_FALSE(physics::PhysicsSolver::HasPairTest(Type::TRIANGLE_MESH, Type::TRIANGLE_MESH));
    EXPECT_FALSE(physics::PhysicsSolver::HasPairTest(Type::HEIGHT_FIELD, Type::TRIANGLE_MESH));
}

/// @brief 世界は、組が持つ接触点を全て診断へ渡す。イベントは組ごとに 1 点しか持たない。
TEST_F(PairFilterTest, WorldExposesEveryContactPointOfTheLastStep)
{
    physics::OBBCollider floorShape({5.0f, 0.5f, 5.0f});
    physics::OBBCollider boxShape({0.5f, 0.5f, 0.5f});
    floorShape.Update({0.0f, -0.5f, 0.0f}, math::Quaternion::Identity());
    m_moving.SetPosition({0.0f, 0.48f, 0.0f});

    physics::World world;
    world.SetGravity(math::Vector3::ZERO);
    world.BeginSceneSync();
    physics::BodyHandle body;
    physics::ColliderHandle floor;
    physics::ColliderHandle box;
    body = world.Registry().SyncBody(body, &m_moving);
    floor = world.Registry().SyncCollider(floor, {.collider = &floorShape});
    box = world.Registry().SyncCollider(box, {.collider = &boxShape, .body = &m_moving});
    world.EndSceneSync();
    world.Step(1.0f / 60.0f);

    ASSERT_EQ(world.GetEnterEvents().size(), 1u);
    EXPECT_EQ(world.GetContacts().size(), 4u);
}

} // namespace fbzz::tests
