/// @file    CollisionDiagnosisTests.cpp
/// @brief   2 つの物が当たらない理由を、起こりうる原因ごとに正しく答えることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Physics/CollisionDiagnosis.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <memory>

namespace fbzz::tests {
namespace {

using Verdict = scene::CollisionVerdict;

/// @brief 剛体を持つ箱と、床の箱を、少し食い込ませて置く。
class CollisionDiagnosisTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        m_box = &m_scene.CreateGameObject("Box");
        m_floor = &m_scene.CreateGameObject("Floor");
        m_box->AddComponent<scene::BoxColliderComponent>().size = {1.0f, 1.0f, 1.0f};
        m_floor->AddComponent<scene::BoxColliderComponent>().size = {10.0f, 1.0f, 10.0f};
        m_box->AddComponent<scene::RigidBodyComponent>().rigidBody = std::make_unique<physics::RigidBody>();
        PlaceBox({0.0f, 0.98f, 0.0f});
    }

    void PlaceBox(const math::Vector3& position) { m_box->transform.worldPosition = position; }
    scene::BoxColliderComponent& BoxShape() { return *m_box->GetComponent<scene::BoxColliderComponent>(); }
    physics::RigidBody& Body() { return *m_box->GetComponent<scene::RigidBodyComponent>()->rigidBody; }
    scene::CollisionDiagnosis Diagnose() { return scene::DiagnoseCollision(m_scene, *m_box, *m_floor, m_options); }

    scene::Scene m_scene; ///< 2 つの物が属するシーン。
    scene::GameObject* m_box = nullptr; ///< 動く箱。
    scene::GameObject* m_floor = nullptr; ///< 動かない床。
    scene::CollisionDiagnosisOptions m_options; ///< 調べる条件。
};

} // namespace

/// @brief 触れている組は、食い込みの深さも答える。
TEST_F(CollisionDiagnosisTest, ReportsTouchingObjectsWithTheirDepth)
{
    const auto result = Diagnose();

    EXPECT_EQ(result.verdict, Verdict::TOUCHING);
    EXPECT_NEAR(result.depth, 0.02f, 1.0e-3f);
    EXPECT_EQ(result.culprit, nullptr);
}

/// @brief トリガーは重なっても押し返さないので、触れている扱いにしない。
TEST_F(CollisionDiagnosisTest, ReportsThatATriggerOnlyDetectsTheOverlap)
{
    BoxShape().isTrigger = true;

    EXPECT_EQ(Diagnose().verdict, Verdict::OVERLAPPING_TRIGGER);
}

/// @brief 離れている組は、箱どうしの間隔を答える。
TEST_F(CollisionDiagnosisTest, ReportsTheGapBetweenSeparatedObjects)
{
    PlaceBox({0.0f, 3.0f, 0.0f});

    const auto result = Diagnose();

    EXPECT_EQ(result.verdict, Verdict::APART);
    EXPECT_NEAR(result.gap, 2.0f, 1.0e-4f);
}

/// @brief コライダーに原因があるときは、どちらの物かも答える。
TEST_F(CollisionDiagnosisTest, NamesTheObjectWhoseColliderIsMissingOrDisabled)
{
    BoxShape().enabled = false;
    EXPECT_EQ(Diagnose().verdict, Verdict::COLLIDER_DISABLED);
    EXPECT_EQ(Diagnose().culprit, m_box);

    BoxShape().enabled = true;
    m_floor->RemoveComponent<scene::BoxColliderComponent>();
    EXPECT_EQ(Diagnose().verdict, Verdict::NO_COLLIDER);
    EXPECT_EQ(Diagnose().culprit, m_floor);
}

/// @brief 当たり判定と関係の無い物を 2 つ選んだだけのときを、片方の付け忘れと区別する。
TEST_F(CollisionDiagnosisTest, NamesNoObjectWhenNeitherHasACollider)
{
    m_box->RemoveComponent<scene::BoxColliderComponent>();
    m_floor->RemoveComponent<scene::BoxColliderComponent>();

    EXPECT_EQ(Diagnose().verdict, Verdict::NO_COLLIDER);
    EXPECT_EQ(Diagnose().culprit, nullptr);
}

/// @brief レイヤーの設定で外れる組は、重なっていてもレイヤーを理由に答える。
TEST_F(CollisionDiagnosisTest, ReportsLayersThatAreSetToIgnoreEachOther)
{
    m_box->layer = 3;
    m_options.layers.Set(3, 0, false);

    EXPECT_EQ(Diagnose().verdict, Verdict::LAYERS_IGNORED);
}

/// @brief 剛体がどちらにも無ければ、動く剛体が要ると答える。
TEST_F(CollisionDiagnosisTest, ReportsThatNeitherObjectCanMove)
{
    m_box->RemoveComponent<scene::RigidBodyComponent>();

    EXPECT_EQ(Diagnose().verdict, Verdict::BOTH_FIXED);
}

/// @brief 床の上で休止した物は «判定しない» ではなく «触れている» と答える。
TEST_F(CollisionDiagnosisTest, ReportsARestingBodyAsTouchingInsteadOfIgnored)
{
    Body().Sleep();

    const auto result = Diagnose();

    EXPECT_EQ(result.verdict, Verdict::TOUCHING);
    EXPECT_TRUE(result.resting);
}

/// @brief 判定の無い形の組は、形を理由に答える。
TEST_F(CollisionDiagnosisTest, ReportsShapePairsThePhysicsCannotTest)
{
    const std::vector<math::Vector3> positions = {{-1.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, -1.0f}};
    const std::vector<uint32_t> indices = {0, 1, 2};
    m_box->RemoveComponent<scene::BoxColliderComponent>();
    m_floor->RemoveComponent<scene::BoxColliderComponent>();
    m_box->AddComponent<scene::MeshColliderComponent>().collider = std::make_unique<physics::TriangleMeshCollider>(positions, indices);
    m_floor->AddComponent<scene::MeshColliderComponent>().collider = std::make_unique<physics::TriangleMeshCollider>(positions, indices);

    EXPECT_EQ(Diagnose().verdict, Verdict::SHAPES_NOT_SUPPORTED);
}

/// @brief 1 回の計算で厚みより大きく動く物は、すり抜ける恐れがあると答える。
TEST_F(CollisionDiagnosisTest, WarnsWhenABodyMovesFartherThanItsThicknessInOneStep)
{
    PlaceBox({0.0f, 5.0f, 0.0f});
    m_options.stepSeconds = 0.02f;
    Body().SetVelocity({0.0f, -10.0f, 0.0f});
    EXPECT_FLOAT_EQ(Diagnose().travelPerStep, 0.0f);

    Body().SetVelocity({0.0f, -200.0f, 0.0f});
    EXPECT_NEAR(Diagnose().travelPerStep, 4.0f, 1.0e-3f);
}

/// @brief 子に付いたコライダーも調べ、いちばん当たりに近い組を答える。
TEST_F(CollisionDiagnosisTest, ChecksTheCollidersOfChildrenAndPicksTheClosestPair)
{
    scene::GameObject& foot = m_scene.CreateGameObject("Foot");
    foot.SetParent(*m_box);
    foot.AddComponent<scene::BoxColliderComponent>().attachToParentBody = true;
    PlaceBox({0.0f, 5.0f, 0.0f});
    foot.transform.worldPosition = {0.0f, 0.98f, 0.0f};

    const auto result = Diagnose();

    EXPECT_EQ(result.verdict, Verdict::TOUCHING);
    EXPECT_EQ(result.objectA, &foot);
}

} // namespace fbzz::tests
