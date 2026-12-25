/// @file    ColliderDebugGeometryCacheTests.cpp
/// @brief   当たり判定の線を使い回す条件と、作り直す条件を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>

#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <Physics/Debug/ColliderDebugGeometryCache.hpp>

#include <memory>
#include <vector>

namespace fbzz::tests {
namespace {

/// @brief 平らな地形と、それを上から見る視点を用意する。
class ColliderDebugGeometryCacheTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        Fixture::SetUp();
        m_field = std::make_unique<physics::HeightFieldCollider>(std::vector<float>(33 * 33, 0.0f), 33, 33, 1.0f, 1.0f);
        m_field->Update(math::Vector3::ZERO, math::Quaternion::Identity());
        m_view.enabled = true;
        m_view.cameraPosition = {0.0f, 5.0f, 0.0f};
    }

    /// @brief 線の配列の先頭。作り直すと、前の結果を持ったままの比較用の写しと中身が食い違う。
    const physics::ColliderDebugGeometry& Lines() { return m_cache.Get(*m_field, m_view); }

    std::unique_ptr<physics::HeightFieldCollider> m_field; ///< 線を求める地形。
    physics::ColliderDebugView m_view; ///< 線を求める視点。
    physics::ColliderDebugGeometryCache m_cache; ///< 検証する対象。
};

/// @brief 2 つの線の並びが同じか。
bool SameLines(const physics::ColliderDebugGeometry& a, const physics::ColliderDebugGeometry& b)
{
    if (a.lines.size() != b.lines.size() || a.outlineLineCount != b.outlineLineCount) {
        return false;
    }
    for (std::size_t index = 0; index < a.lines.size(); ++index) {
        if (!(a.lines[index].from == b.lines[index].from) || !(a.lines[index].to == b.lines[index].to)) {
            return false;
        }
    }
    return true;
}

} // namespace

/// @brief 同じ形と同じ視点では、作った線をそのまま返す。
TEST_F(ColliderDebugGeometryCacheTest, ReturnsTheSameStorageWhileNothingMoves)
{
    const physics::DebugLine* first = Lines().lines.data();
    m_cache.EndFrame();

    EXPECT_EQ(Lines().lines.data(), first);
    EXPECT_TRUE(SameLines(Lines(), physics::BuildColliderDebugGeometry(*m_field, m_view)));
}

/// @brief カメラか視錐台が動いたら、新しい視点で作り直す。
TEST_F(ColliderDebugGeometryCacheTest, RebuildsWhenTheViewChanges)
{
    (void)Lines();
    m_view.cameraPosition = {200.0f, 5.0f, 0.0f};
    EXPECT_TRUE(SameLines(Lines(), physics::BuildColliderDebugGeometry(*m_field, m_view)));

    const math::Frustum away = math::Frustum::FromViewProjection(math::Matrix4::Translate({1000.0f, 0.0f, 0.0f}));
    m_view.frustum = &away;
    EXPECT_TRUE(SameLines(Lines(), physics::BuildColliderDebugGeometry(*m_field, m_view)));
}

/// @brief 形が動いたら、同じ視点でも作り直す。
TEST_F(ColliderDebugGeometryCacheTest, RebuildsWhenTheShapeMoves)
{
    (void)Lines();
    m_field->Update({0.0f, 3.0f, 0.0f}, math::Quaternion::Identity());

    EXPECT_TRUE(SameLines(Lines(), physics::BuildColliderDebugGeometry(*m_field, m_view)));
}

/// @brief 輪郭を後から用意したメッシュは、輪郭の入った線に作り直す。
TEST_F(ColliderDebugGeometryCacheTest, PicksUpAnOutlinePreparedAfterTheFirstUse)
{
    physics::TriangleMeshCollider mesh({{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f}, {2.0f, 0.0f, 0.0f}}, {0, 1, 2});
    ASSERT_EQ(m_cache.Get(mesh, m_view).outlineLineCount, 0u);

    physics::PrepareColliderDebugGeometry(mesh);

    EXPECT_EQ(m_cache.Get(mesh, m_view).outlineLineCount, 3u);
}

/// @brief 描かなくなった形の線は残さない。
TEST_F(ColliderDebugGeometryCacheTest, DropsShapesThatWereNotDrawnInTheLastFrame)
{
    (void)Lines();
    m_cache.EndFrame();
    EXPECT_EQ(m_cache.Size(), 1u);

    m_cache.EndFrame();
    EXPECT_EQ(m_cache.Size(), 0u);
}

/// @brief 線の少ない形は使い回しの対象にしない。
TEST_F(ColliderDebugGeometryCacheTest, HandlesOnlyShapesWithManyLines)
{
    const physics::OBBCollider box({1.0f, 1.0f, 1.0f});

    EXPECT_TRUE(physics::ColliderDebugGeometryCache::Handles(*m_field));
    EXPECT_FALSE(physics::ColliderDebugGeometryCache::Handles(box));
}

} // namespace fbzz::tests
