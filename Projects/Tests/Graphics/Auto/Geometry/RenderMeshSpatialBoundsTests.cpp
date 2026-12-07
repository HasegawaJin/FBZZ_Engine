/// @file    RenderMeshSpatialBoundsTests.cpp
/// @brief   球・境界箱・視錐台の保守的な判定が、安全でない値と境界で偽陰性を出さないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/Renderer/Visibility/RenderMeshSpatialBounds.hpp"
#include <Math/Scalar/MathUtils.hpp>
#include <limits>

namespace fbzz::tests {
namespace {
using namespace renderer::spatial_detail;

math::Frustum View()
{
    return math::Frustum::FromViewProjection(math::Matrix4::Perspective(math::ToRad(70.0f), 1.2f, 0.1f, 200.0f)
        * math::Matrix4::LookAt({0, 0, 0}, {0, 0, 1}, math::Vector3::UP));
}

MeshSource Sphere(const math::Vector3& center, float radius)
{
    MeshSource source;
    source.center = center;
    source.radius = radius;
    return source;
}
class RenderMeshSpatialBoundsTest : public testkit::Fixture {};
} /// @note namespace

/// @brief Non-positive, non-finite and huge spheres are not safe bounded spheres.
TEST_F(RenderMeshSpatialBoundsTest, UnsafeSpheresAreRejected)
{
    EXPECT_TRUE(MeshBoundsMath::SafeSphere(Sphere({1, 2, 3}, 1.0f)));
    EXPECT_FALSE(MeshBoundsMath::SafeSphere(Sphere({1, 2, 3}, 0.0f)));
    EXPECT_FALSE(MeshBoundsMath::SafeSphere(Sphere({1, 2, 3}, std::numeric_limits<float>::quiet_NaN())));
    EXPECT_FALSE(MeshBoundsMath::SafeSphere(Sphere({std::numeric_limits<float>::infinity(), 0, 0}, 1.0f)));
    EXPECT_FALSE(MeshBoundsMath::SafeSphere(Sphere({1.0e11f, 0, 0}, 1.0f)));
}

/// @brief The sphere box encloses the sphere and merging encloses both boxes.
TEST_F(RenderMeshSpatialBoundsTest, SphereBoundsEncloseTheSphereAndMergeEnclosesBoth)
{
    const auto a = MeshBoundsMath::SphereBounds(Sphere({0, 0, 0}, 2.0f));
    const auto b = MeshBoundsMath::SphereBounds(Sphere({10, 0, 0}, 1.0f));
    EXPECT_LE(a.low.x, -2.0f);
    EXPECT_GE(a.high.x, 2.0f);
    const auto merged = MeshBoundsMath::Merge(a, b);
    EXPECT_LE(merged.low.x, a.low.x);
    EXPECT_GE(merged.high.x, b.high.x);
}

/// @brief A box in front of the view matches and a box far behind it does not.
TEST_F(RenderMeshSpatialBoundsTest, BoundsMatchAcceptsVisibleBoxAndRejectsBoxBehindTheView)
{
    const auto view = View();
    const auto front = MeshBoundsMath::SphereBounds(Sphere({0, 0, 20}, 1.0f));
    const auto behind = MeshBoundsMath::SphereBounds(Sphere({0, 0, -50}, 1.0f));
    EXPECT_TRUE(MeshBoundsMath::BoundsMatch(front, view));
    EXPECT_FALSE(MeshBoundsMath::BoundsMatch(behind, view));
}

/// @brief A valid frustum is safe and a sphere in front of it matches.
TEST_F(RenderMeshSpatialBoundsTest, ValidFrustumIsSafeAndMatchesAVisibleSphere)
{
    const auto view = View();
    EXPECT_TRUE(MeshBoundsMath::SafeFrustum(view));
    const math::Frustum* volumes[] = {&view};
    EXPECT_TRUE(MeshBoundsMath::SphereMatches(Sphere({0, 0, 20}, 1.0f), volumes));
    EXPECT_FALSE(MeshBoundsMath::SphereMatches(Sphere({0, 0, -50}, 1.0f), volumes));
}

} /// @note namespace fbzz::tests
