/// @file    ColliderSyncTests.cpp
/// @brief   コライダーがどの剛体に属し、どの向きで物理と可視化へ渡るかを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Systems/Physics/ColliderSync.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Dynamics/RigidBody.hpp>
#include <memory>

namespace fbzz::tests {
namespace {

const math::Quaternion BODY_ROTATION = math::Quaternion::FromAxisAngle({0.0f, 1.0f, 0.0f}, 0.6f); ///< 剛体の向き。
const math::Quaternion CHILD_ROTATION = math::Quaternion::FromAxisAngle({1.0f, 0.0f, 0.0f}, 0.9f); ///< 剛体と区別できる、子の向き。

/// @brief 剛体を持つ親の下に、箱のコライダーだけを持つ子を置く。
class ColliderSyncTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        m_body = &m_scene.CreateGameObject("Body");
        m_child = &m_scene.CreateGameObject("Hit shape");
        m_child->SetParent(*m_body);
        m_body->transform.worldRotation = BODY_ROTATION;
        m_child->transform.worldRotation = CHILD_ROTATION;
        m_child->transform.worldPosition = {1.0f, 2.0f, 3.0f};
        m_body->AddComponent<scene::RigidBodyComponent>().rigidBody = std::make_unique<physics::RigidBody>();
        m_child->AddComponent<scene::BoxColliderComponent>();
    }

    scene::BoxColliderComponent& Box() { return *m_child->GetComponent<scene::BoxColliderComponent>(); }

    /// @brief 子のコライダーを同期し、物理へ渡る箱を返す。
    const physics::OBBCollider& SyncedBox()
    {
        EXPECT_TRUE(scene::PrepareCollider(m_scene, *m_child, Box()));
        return static_cast<const physics::OBBCollider&>(*Box().collider);
    }

    scene::Scene m_scene; ///< 親子を持つシーン。
    scene::GameObject* m_body = nullptr; ///< 剛体を持つ親。
    scene::GameObject* m_child = nullptr; ///< コライダーを持つ子。
};

} // namespace

/// @brief 親の剛体に付けたコライダーは、その剛体のものとして、剛体の向きで扱う。
/// @note 物理は剛体の回転だけで当たりを動かす。自分の向きのまま描くと、見えている形と当たる形がずれる。
TEST_F(ColliderSyncTest, ShapeAttachedToAnAncestorBodyTakesTheRotationOfThatBody)
{
    Box().attachToParentBody = true;

    EXPECT_EQ(scene::FindColliderBodyOwner(*m_child, Box()), m_body);
    EXPECT_QUAT_NEAR(SyncedBox().GetRotation(), BODY_ROTATION, 1.0e-5f);
    EXPECT_VEC3_NEAR(SyncedBox().GetCenter(), math::Vector3(1.0f, 2.0f, 3.0f), 1.0e-5f);
}

/// @brief 付けると申告していないコライダーは、親に剛体があっても自分の向きのまま動かない物として扱う。
TEST_F(ColliderSyncTest, ShapeThatIsNotAttachedKeepsItsOwnRotation)
{
    Box().attachToParentBody = false;

    EXPECT_EQ(scene::FindColliderBodyOwner(*m_child, Box()), nullptr);
    EXPECT_QUAT_NEAR(SyncedBox().GetRotation(), CHILD_ROTATION, 1.0e-5f);
}

/// @brief 無効にした剛体は物理に登録されないので、属する剛体として数えない。
TEST_F(ColliderSyncTest, DisabledBodyDoesNotOwnShapes)
{
    Box().attachToParentBody = true;
    m_body->GetComponent<scene::RigidBodyComponent>()->enabled = false;

    EXPECT_EQ(scene::FindColliderBodyOwner(*m_child, Box()), nullptr);
    EXPECT_QUAT_NEAR(SyncedBox().GetRotation(), CHILD_ROTATION, 1.0e-5f);
}

} // namespace fbzz::tests
