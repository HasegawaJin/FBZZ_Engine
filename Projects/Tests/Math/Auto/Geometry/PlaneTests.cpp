/// @file    PlaneTests.cpp
/// @brief   Plane の符号付き距離・正規化・3 点からの生成が dot(n,p)+d=0 の規約どおりであることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-08
///
/// distance の符号規約 (+d か -d か) を取り違えると、視錐台カリングが «裏返って»
/// 見えるものだけ消える。落ちないので、絵を見るまで気づけない。
#include <TestKit/TestKit.hpp>

#include <Math/Scalar/MathUtils.hpp>
#include <Math/Geometry/Plane.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::tests {

class PlaneTest : public testkit::Fixture {};

/// @name 符号付き距離

/// @brief Signed distance is positive on the normal side.
TEST_F(PlaneTest, SignedDistanceIsPositiveOnTheNormalSide)
{
    const math::Plane ground(math::Vector3::UP, 0.0f);

    EXPECT_NEAR(ground.SignedDistanceTo({0.0f, 5.0f, 0.0f}), 5.0f, testkit::kTolerance);
    EXPECT_NEAR(ground.SignedDistanceTo({0.0f, -5.0f, 0.0f}), -5.0f, testkit::kTolerance);
}

/// @brief Signed distance is zero on the plane.
TEST_F(PlaneTest, SignedDistanceIsZeroOnThePlane)
{
    const math::Plane ground(math::Vector3::UP, 0.0f);

    EXPECT_NEAR(ground.SignedDistanceTo({100.0f, 0.0f, -100.0f}), 0.0f, testkit::kTolerance);
}

/// @brief Distance offsets the plane against the normal.
TEST_F(PlaneTest, DistanceOffsetsThePlaneAgainstTheNormal)
{
    // dot(n,p) + d = 0 なので、d = -3 の平面は法線方向へ +3 だけ動く。
    const math::Plane raised(math::Vector3::UP, -3.0f);

    EXPECT_NEAR(raised.SignedDistanceTo({0.0f, 3.0f, 0.0f}), 0.0f, testkit::kTolerance);
    EXPECT_NEAR(raised.SignedDistanceTo({0.0f, 0.0f, 0.0f}), -3.0f, testkit::kTolerance);
}

/// @brief Is on positive side includes the plane itself.
TEST_F(PlaneTest, IsOnPositiveSideIncludesThePlaneItself)
{
    const math::Plane ground(math::Vector3::UP, 0.0f);

    EXPECT_TRUE(ground.IsOnPositiveSide({0.0f, 0.0f, 0.0f}));
    EXPECT_TRUE(ground.IsOnPositiveSide({0.0f, 0.1f, 0.0f}));
    EXPECT_FALSE(ground.IsOnPositiveSide({0.0f, -0.1f, 0.0f}));
}

/// @name 正規化

/// @brief Normalized scales the distance with the normal.
TEST_F(PlaneTest, NormalizedScalesTheDistanceWithTheNormal)
{
    // 法線だけ割って distance を放置すると、平面が原点方向へずれる。
    const math::Plane scaled({0.0f, 4.0f, 0.0f}, -8.0f);

    const math::Plane normalized = scaled.Normalized();

    EXPECT_VEC3_NEAR(normalized.normal, math::Vector3::UP, testkit::kTolerance);
    EXPECT_NEAR(normalized.distance, -2.0f, testkit::kTolerance);
}

/// @brief Normalized preserves the set of points on the plane.
TEST_F(PlaneTest, NormalizedPreservesTheSetOfPointsOnThePlane)
{
    const math::Plane scaled({0.0f, 4.0f, 0.0f}, -8.0f);

    const math::Plane normalized = scaled.Normalized();

    EXPECT_NEAR(normalized.SignedDistanceTo({0.0f, 2.0f, 0.0f}), 0.0f, testkit::kTolerance);
}

/// @brief Normalized leaves a degenerate plane untouched.
TEST_F(PlaneTest, NormalizedLeavesADegeneratePlaneUntouched)
{
    // 長さ 0 の法線を割ると NaN になる。呼び出し側で分岐させないため、そのまま返す契約。
    const math::Plane degenerate(math::Vector3::ZERO, 7.0f);

    const math::Plane normalized = degenerate.Normalized();

    EXPECT_VEC3_NEAR(normalized.normal, math::Vector3::ZERO, testkit::kTolerance);
    EXPECT_NEAR(normalized.distance, 7.0f, testkit::kTolerance);
}

/// @name 生成

/// @brief From normal and point normalizes the given normal.
TEST_F(PlaneTest, FromNormalAndPointNormalizesTheGivenNormal)
{
    const math::Plane plane = math::Plane::FromNormalAndPoint({0.0f, 10.0f, 0.0f},
                                                              {0.0f, 2.0f, 0.0f});

    EXPECT_VEC3_NEAR(plane.normal, math::Vector3::UP, testkit::kTolerance);
    EXPECT_NEAR(plane.distance, -2.0f, testkit::kTolerance);
}

/// @brief From normal and point puts the point on the plane.
TEST_F(PlaneTest, FromNormalAndPointPutsThePointOnThePlane)
{
    const math::Vector3 point(3.0f, -4.0f, 5.0f);
    const math::Vector3 normal = Rng().NextUnitVector3();

    const math::Plane plane = math::Plane::FromNormalAndPoint(normal, point);

    EXPECT_NEAR(plane.SignedDistanceTo(point), 0.0f, testkit::kTolerance);
}

/// @brief Default plane is the ground at the origin.
TEST_F(PlaneTest, DefaultPlaneIsTheGroundAtTheOrigin)
{
    const math::Plane plane;

    EXPECT_VEC3_NEAR(plane.normal, math::Vector3::UP, testkit::kTolerance);
    EXPECT_NEAR(plane.distance, 0.0f, testkit::kTolerance);
}

} // namespace fbzz::tests
