/// @file    ColliderDebugGeometryTests.cpp
/// @brief   コライダー可視化のワイヤーが、実際の衝突形状と同じ場所に出ることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-09
/// @note 線端の位置と、重い形状の表示で使う線分の予算・視点による細かさを検証する。
#include <TestKit/TestKit.hpp>

#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/Shapes/AABBCollider.hpp>
#include <Physics/Collision/Shapes/CapsuleCollider.hpp>
#include <Physics/Debug/ColliderDebugGeometry.hpp>
#include <Physics/Collision/Shapes/ConvexHullCollider.hpp>
#include <Physics/Collision/Shapes/CylinderCollider.hpp>
#include <Physics/Collision/Shapes/HeightFieldCollider.hpp>
#include <Physics/Collision/Shapes/OBBCollider.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {

/// @note 円の閉じた輪を検証するために生成側と分割数を揃える。
constexpr int kCircleSegments = 24;
constexpr int kArcSegments    = kCircleSegments / 2;
/// @note 面の格子の上限。最後に開いた三角形の分だけ、わずかに超えてよい。
constexpr std::size_t kMaxSurfaceLines = 16384;
constexpr std::size_t kLeafLineAllowance = 64;

constexpr std::size_t kBoxEdgeCount = 12;

std::vector<math::Vector3> Endpoints(const physics::ColliderDebugGeometry& geometry)
{
    std::vector<math::Vector3> points;
    points.reserve(geometry.lines.size() * 2);
    for (const physics::DebugLine& line : geometry.lines) {
        points.push_back(line.from);
        points.push_back(line.to);
    }
    return points;
}

float DistanceToSegment(const math::Vector3& point,
                        const math::Vector3& start,
                        const math::Vector3& end)
{
    const math::Vector3 segment = end - start;
    const float lenSq = segment.LengthSq();
    const float t = lenSq > 1e-8f
        ? std::clamp(math::Vector3::Dot(point - start, segment) / lenSq, 0.0f, 1.0f)
        : 0.0f;
    return (point - (start + segment * t)).Length();
}

/// @note 箱の面の途中ではなく角にある端点を検出する。
bool IsCornerOf(const math::Vector3& point, const physics::AABB& bounds)
{
    const auto OnEdge = [](float value, float low, float high) {
        return std::abs(value - low) < testkit::kTolerance ||
               std::abs(value - high) < testkit::kTolerance;
    };
    return OnEdge(point.x, bounds.min.x, bounds.max.x) &&
           OnEdge(point.y, bounds.min.y, bounds.max.y) &&
           OnEdge(point.z, bounds.min.z, bounds.max.z);
}

/// @note y = 0 に広がる cells × cells の格子メッシュ。三角形数は cells² × 2。
void BuildGrid(int cells,
               std::vector<math::Vector3>& positions,
               std::vector<std::uint32_t>& indices)
{
    const int side = cells + 1;
    for (int z = 0; z < side; ++z)
        for (int x = 0; x < side; ++x)
            positions.push_back({ static_cast<float>(x), 0.0f, static_cast<float>(z) });

    for (int z = 0; z < cells; ++z) {
        for (int x = 0; x < cells; ++x) {
            const std::uint32_t base = static_cast<std::uint32_t>(z * side + x);
            const std::uint32_t next = base + static_cast<std::uint32_t>(side);
            indices.insert(indices.end(), { base, next, base + 1u });
            indices.insert(indices.end(), { base + 1u, next, next + 1u });
        }
    }
}

/// @note 一辺 size の立方体。面ごとに頂点を分け、法線や UV の継ぎ目があるモデルと同じ並びにする。
physics::TriangleMeshCollider BuildCubeMesh(float size)
{
    const std::array<math::Vector3, 3> axes = {math::Vector3::RIGHT, math::Vector3::UP, math::Vector3::FORWARD};
    std::vector<math::Vector3> positions;
    std::vector<std::uint32_t> indices;
    for (std::size_t axis = 0; axis < axes.size(); ++axis) {
        const math::Vector3 normal = axes[axis] * (size * 0.5f);
        const math::Vector3 sideA = axes[(axis + 1) % 3] * (size * 0.5f);
        const math::Vector3 sideB = axes[(axis + 2) % 3] * (size * 0.5f);
        for (const float sign : {-1.0f, 1.0f}) {
            const auto base = static_cast<std::uint32_t>(positions.size());
            const math::Vector3 center = normal * sign;
            positions.insert(positions.end(), {center - sideA - sideB, center + sideA - sideB,
                                               center + sideA + sideB, center - sideA + sideB});
            if (sign > 0.0f) {
                indices.insert(indices.end(), {base, base + 1u, base + 2u, base, base + 2u, base + 3u});
            }
            else {
                indices.insert(indices.end(), {base, base + 2u, base + 1u, base, base + 3u, base + 2u});
            }
        }
    }
    return physics::TriangleMeshCollider(positions, indices);
}

/// @brief 向きを無視した線分の一覧に、同じものが 2 つ以上あるか。
bool HasDuplicateLines(const physics::ColliderDebugGeometry& geometry)
{
    using Key = std::array<long long, 6>;
    const auto Quantize = [](const math::Vector3& a, const math::Vector3& b) {
        const auto Round = [](float value) { return std::llround(static_cast<double>(value) * 1000.0); };
        std::array<long long, 3> from = {Round(a.x), Round(a.y), Round(a.z)};
        std::array<long long, 3> to = {Round(b.x), Round(b.y), Round(b.z)};
        if (to < from) {
            std::swap(from, to);
        }
        return Key{from[0], from[1], from[2], to[0], to[1], to[2]};
    };
    std::set<Key> seen;
    for (const physics::DebugLine& line : geometry.lines) {
        if (!seen.insert(Quantize(line.from, line.to)).second) {
            return true;
        }
    }
    return false;
}

std::vector<math::Vector3> CubePoints(float half)
{
    return {
        { -half, -half, -half }, {  half, -half, -half },
        { -half,  half, -half }, {  half,  half, -half },
        { -half, -half,  half }, {  half, -half,  half },
        { -half,  half,  half }, {  half,  half,  half },
    };
}

} /// @note namespace

class ColliderDebugGeometryTest : public testkit::Fixture {};

/// @name 箱

/// @brief Draws twelve edges on the corners of an AABB.
TEST_F(ColliderDebugGeometryTest, DrawsTwelveEdgesOnTheCornersOfAnAABB)
{
    physics::AABBCollider box(math::Vector3(1.0f, 2.0f, 3.0f));
    box.Update(math::Vector3(4.0f, 0.0f, 0.0f), math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(box);

    ASSERT_EQ(geometry.lines.size(), kBoxEdgeCount);
    for (const math::Vector3& point : Endpoints(geometry))
        EXPECT_TRUE(IsCornerOf(point, box.GetAABB()));
}

/// @brief Draws the rotated corners of an OBB.
TEST_F(ColliderDebugGeometryTest, DrawsTheRotatedCornersOfAnOBB)
{
    physics::OBBCollider obb(math::Vector3(1.0f, 1.0f, 1.0f));
    obb.Update(math::Vector3::ZERO,
               math::Quaternion::FromAxisAngle(math::Vector3::UP, math::PI * 0.25f));

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(obb);

    ASSERT_EQ(geometry.lines.size(), kBoxEdgeCount);
    // OBB を外接 AABB で描くと «回した箱» が軸整合のまま太って見え、
    //       実際の当たり判定より広い場所を信じてしまう。角そのものを使うことを固定する。
    const std::array<math::Vector3, 8> corners = obb.GetCorners();
    for (const math::Vector3& point : Endpoints(geometry)) {
        const bool matchesACorner = std::any_of(corners.begin(), corners.end(),
            [&](const math::Vector3& corner) {
                return (point - corner).LengthSq() < testkit::kEpsilon;
            });
        EXPECT_TRUE(matchesACorner);
    }
}

/// @name 球

/// @brief Draws three closed circles on the sphere surface.
TEST_F(ColliderDebugGeometryTest, DrawsThreeClosedCirclesOnTheSphereSurface)
{
    physics::SphereCollider sphere(2.0f);
    const math::Vector3 center(1.0f, -2.0f, 3.0f);
    sphere.Update(center, math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(sphere);

    EXPECT_EQ(geometry.lines.size(), static_cast<std::size_t>(3 * kCircleSegments));
    for (const math::Vector3& point : Endpoints(geometry))
        EXPECT_NEAR((point - center).Length(), sphere.m_radius, testkit::kTolerance);
}

/// @brief Draws the three sphere circles on orthogonal planes.
TEST_F(ColliderDebugGeometryTest, DrawsTheThreeSphereCirclesOnOrthogonalPlanes)
{
    physics::SphereCollider sphere(1.0f);
    sphere.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(sphere);

    // 3 本とも同じ平面に出ると «球ではなく円» に見える。各軸に垂直な輪が 1 本ずつ要る。
    const auto CountInPlaneNormalTo = [&](int axis) {
        return std::count_if(geometry.lines.begin(), geometry.lines.end(),
            [&](const physics::DebugLine& line) {
                return std::abs((&line.from.x)[axis]) < testkit::kTolerance &&
                       std::abs((&line.to.x)[axis]) < testkit::kTolerance;
            });
    };

    EXPECT_EQ(CountInPlaneNormalTo(0), kCircleSegments);
    EXPECT_EQ(CountInPlaneNormalTo(1), kCircleSegments);
    EXPECT_EQ(CountInPlaneNormalTo(2), kCircleSegments);
}

/// @name カプセル

/// @brief Keeps every capsule endpoint on the capsule surface.
TEST_F(ColliderDebugGeometryTest, KeepsEveryCapsuleEndpointOnTheCapsuleSurface)
{
    physics::CapsuleCollider capsule(0.5f, 1.5f);
    capsule.Update(math::Vector3(0.0f, 2.0f, 0.0f),
                   math::Quaternion::FromAxisAngle(math::Vector3::FORWARD, math::PI * 0.5f));

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(capsule);

    // 2 本の輪 + 4 本の縦アーク + 4 本の側線。回転させても «中心線から半径ちょうど» が崩れない。
    EXPECT_EQ(geometry.lines.size(),
              static_cast<std::size_t>(2 * kCircleSegments + 4 * kArcSegments + 4));
    for (const math::Vector3& point : Endpoints(geometry)) {
        EXPECT_NEAR(DistanceToSegment(point, capsule.GetSegmentStart(), capsule.GetSegmentEnd()),
                    capsule.m_radius,
                    testkit::kLooseTolerance);
    }
}

/// @brief Adds the silhouette circle when the camera is known.
TEST_F(ColliderDebugGeometryTest, AddsTheSphereSilhouetteForTheCamera)
{
    physics::SphereCollider sphere(2.0f);
    sphere.Update(math::Vector3::ZERO, math::Quaternion::Identity());
    const physics::ColliderDebugView view{.cameraPosition = {3.0f, 5.0f, -4.0f}, .enabled = true};

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(sphere, view);

    ASSERT_EQ(geometry.lines.size(), static_cast<std::size_t>(4 * kCircleSegments));
    // 縁の円は球面に乗り、カメラからの視線がその点で球に接する。
    for (std::size_t i = 3 * kCircleSegments; i < geometry.lines.size(); ++i) {
        const math::Vector3& point = geometry.lines[i].from;
        EXPECT_NEAR(point.Length(), sphere.m_radius, testkit::kLooseTolerance);
        EXPECT_NEAR(math::Vector3::Dot(point, view.cameraPosition - point), 0.0f, testkit::kLooseTolerance);
    }
}

/// @brief Draws a capsule without a cylindrical part as a sphere.
TEST_F(ColliderDebugGeometryTest, DrawsACapsuleWithoutACylinderAsASphere)
{
    physics::CapsuleCollider capsule(0.5f, 0.0f);
    capsule.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    // 中心線が 1 点に潰れたカプセルは、当たりも球になる。箱で描くと、実際には当たらない角が見えてしまう。
    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(capsule);
    ASSERT_FALSE(geometry.lines.empty());
    for (const math::Vector3& point : Endpoints(geometry)) {
        EXPECT_NEAR(point.Length(), capsule.m_radius, testkit::kTolerance);
    }
}

/// @name 円柱

/// @brief Keeps every cylinder endpoint on the cap rims.
TEST_F(ColliderDebugGeometryTest, KeepsEveryCylinderEndpointOnTheCapRims)
{
    physics::CylinderCollider cylinder(0.75f, 2.0f);
    cylinder.Update(math::Vector3(3.0f, 0.0f, 0.0f), math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(cylinder);

    // 2 本の輪 + 4 本の側線。カプセルと違い縁が鋭いので、端点はすべて上下の円周上に乗る。
    EXPECT_EQ(geometry.lines.size(), static_cast<std::size_t>(2 * kCircleSegments + 4));
    for (const math::Vector3& point : Endpoints(geometry)) {
        const math::Vector3 offset = point - cylinder.GetCenter();
        const float axial = math::Vector3::Dot(offset, cylinder.GetAxis());
        const float radial = (offset - cylinder.GetAxis() * axial).Length();

        EXPECT_NEAR(std::abs(axial), cylinder.m_halfHeight, testkit::kTolerance);
        EXPECT_NEAR(radial, cylinder.m_radius, testkit::kTolerance);
    }
}

/// @brief Draws a cylinder without height as a single disk.
TEST_F(ColliderDebugGeometryTest, DrawsACylinderWithoutHeightAsADisk)
{
    physics::CylinderCollider cylinder(0.75f, 0.0f);
    cylinder.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(cylinder);
    EXPECT_EQ(geometry.lines.size(), static_cast<std::size_t>(kCircleSegments));
    for (const math::Vector3& point : Endpoints(geometry)) {
        EXPECT_NEAR(point.y, 0.0f, testkit::kTolerance);
        EXPECT_NEAR(point.Length(), cylinder.m_radius, testkit::kTolerance);
    }
}

/// @name 三角メッシュ / ハイトフィールド

/// @brief Lists the corners of a mesh first and leaves out flat diagonals.
TEST_F(ColliderDebugGeometryTest, ListsTheCornersOfAMeshBeforeItsSurface)
{
    physics::TriangleMeshCollider cube = BuildCubeMesh(2.0f);
    cube.Update(math::Vector3::ZERO, math::Quaternion::Identity());
    physics::PrepareColliderDebugGeometry(cube);

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(cube);

    // 頂点が面ごとに分かれていても、立方体の角は 12 本。面を割る対角線は角ではないので、輪郭に混ざらない。
    ASSERT_EQ(geometry.outlineLineCount, kBoxEdgeCount);
    for (std::size_t i = 0; i < geometry.outlineLineCount; ++i) {
        EXPECT_NEAR((geometry.lines[i].to - geometry.lines[i].from).Length(), 2.0f, testkit::kTolerance);
    }
}

/// @brief Returns only the surface until the outline is prepared.
TEST_F(ColliderDebugGeometryTest, ReturnsOnlyTheSurfaceBeforeTheOutlineIsPrepared)
{
    physics::TriangleMeshCollider cube = BuildCubeMesh(2.0f);
    cube.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(cube);

    EXPECT_EQ(geometry.outlineLineCount, 0u);
    EXPECT_FALSE(geometry.lines.empty());
}

/// @brief Moves the outline together with the collider.
TEST_F(ColliderDebugGeometryTest, MovesTheMeshOutlineWithTheCollider)
{
    physics::TriangleMeshCollider cube = BuildCubeMesh(2.0f);
    cube.Update(math::Vector3::ZERO, math::Quaternion::Identity());
    physics::PrepareColliderDebugGeometry(cube);

    const math::Vector3 center(10.0f, 3.0f, -5.0f);
    cube.Update(center, math::Quaternion::FromAxisAngle(math::Vector3::UP, math::PI * 0.25f));
    physics::PrepareColliderDebugGeometry(cube);
    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(cube);

    ASSERT_EQ(geometry.outlineLineCount, kBoxEdgeCount);
    for (const math::Vector3& point : Endpoints(geometry)) {
        EXPECT_NEAR((point - center).Length(), std::sqrt(3.0f), testkit::kLooseTolerance);
    }
}

/// @brief Draws the interior edges of a mesh only once.
TEST_F(ColliderDebugGeometryTest, DrawsEachInteriorMeshEdgeOnlyOnce)
{
    std::vector<math::Vector3> positions;
    std::vector<std::uint32_t> indices;
    BuildGrid(4, positions, indices);
    physics::TriangleMeshCollider mesh(positions, indices);
    mesh.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(mesh);

    EXPECT_FALSE(geometry.lines.empty());
    EXPECT_FALSE(HasDuplicateLines(geometry));
}

/// @brief Draws nothing for a mesh without triangles.
TEST_F(ColliderDebugGeometryTest, DrawsNothingForAMeshWithoutTriangles)
{
    physics::TriangleMeshCollider mesh({}, {});
    mesh.Update(math::Vector3::ZERO, math::Quaternion::Identity());
    physics::PrepareColliderDebugGeometry(mesh);

    EXPECT_TRUE(physics::BuildColliderDebugGeometry(mesh).lines.empty());
}

/// @brief Keeps a large mesh inside the line budget with and without a view.
TEST_F(ColliderDebugGeometryTest, KeepsALargeMeshInsideTheLineBudget)
{
    std::vector<math::Vector3> positions;
    std::vector<std::uint32_t> indices;
    BuildGrid(160, positions, indices);
    physics::TriangleMeshCollider mesh(positions, indices);
    mesh.Update(math::Vector3::ZERO, math::Quaternion::Identity());
    ASSERT_GT(mesh.GetBVH().triangles.size() * 3 / 2, kMaxSurfaceLines);

    const physics::ColliderDebugView view{.cameraPosition = {80.0f, 1.0f, 80.0f}, .surfaceRadius = 1000.0f, .enabled = true};
    for (const auto& geometry : {physics::BuildColliderDebugGeometry(mesh), physics::BuildColliderDebugGeometry(mesh, view)}) {
        EXPECT_FALSE(geometry.lines.empty());
        EXPECT_LE(geometry.lines.size(), kMaxSurfaceLines + kLeafLineAllowance);
    }
}

/// @brief Fills the budget from the triangles nearest to the camera.
TEST_F(ColliderDebugGeometryTest, FillsTheMeshSurfaceFromTheCameraOutwards)
{
    std::vector<math::Vector3> positions;
    std::vector<std::uint32_t> indices;
    BuildGrid(160, positions, indices);
    physics::TriangleMeshCollider mesh(positions, indices);
    mesh.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const math::Vector3 camera(20.0f, 0.5f, 20.0f);
    const physics::ColliderDebugView view{.cameraPosition = camera, .surfaceRadius = 1000.0f, .enabled = true};
    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(mesh, view);

    // 上限で打ち切られるのは遠い側。カメラの足元の三角形が抜けると、見ている場所の形が分からなくなる。
    const bool coversFeet = std::any_of(geometry.lines.begin(), geometry.lines.end(), [&](const physics::DebugLine& line) {
        return DistanceToSegment(camera, line.from, line.to) < 1.0f;
    });
    const bool coversOppositeCorner = std::any_of(geometry.lines.begin(), geometry.lines.end(), [](const physics::DebugLine& line) {
        return line.from.x > 155.0f && line.from.z > 155.0f;
    });
    EXPECT_TRUE(coversFeet);
    EXPECT_FALSE(coversOppositeCorner);
}

/// @brief Skips surface lines outside the frustum.
TEST_F(ColliderDebugGeometryTest, SkipsTheMeshSurfaceOutsideTheFrustum)
{
    std::vector<math::Vector3> positions;
    std::vector<std::uint32_t> indices;
    BuildGrid(32, positions, indices);
    physics::TriangleMeshCollider mesh(positions, indices);
    mesh.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    // 単位行列の視錐台は、x と y が -1 〜 1、z が 0 〜 1 の箱になる。
    const math::Frustum frustum = math::Frustum::FromViewProjection(math::Matrix4::Identity());
    physics::ColliderDebugView view{.cameraPosition = {0.0f, 0.0f, 0.0f}, .enabled = true};
    const std::size_t allLines = physics::BuildColliderDebugGeometry(mesh, view).lines.size();
    view.frustum = &frustum;
    const std::size_t visibleLines = physics::BuildColliderDebugGeometry(mesh, view).lines.size();

    EXPECT_GT(visibleLines, 0u);
    EXPECT_LT(visibleLines, allLines / 4);
}

/// @brief Draws the cells of a small height field and its border as the outline.
TEST_F(ColliderDebugGeometryTest, DrawsEveryCellOfASmallHeightFieldOnce)
{
    physics::HeightFieldCollider field(std::vector<float>(9, 0.0f), 3, 3, 1.0f, 1.0f);
    field.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(field);

    // 2 x 2 セル。外周 8 本、内側の格子 4 本、対角線 4 本。
    EXPECT_EQ(geometry.outlineLineCount, 8u);
    EXPECT_EQ(geometry.lines.size(), 16u);
    EXPECT_FALSE(HasDuplicateLines(geometry));
}

/// @brief Keeps every height field endpoint on the vertices used for collision.
TEST_F(ColliderDebugGeometryTest, KeepsHeightFieldLinesOnTheCollisionVertices)
{
    constexpr int kSide = 65;
    std::vector<float> heights(static_cast<std::size_t>(kSide * kSide));
    for (std::size_t i = 0; i < heights.size(); ++i) {
        heights[i] = std::sin(static_cast<float>(i % kSide) * 0.3f) * 2.0f;
    }
    physics::HeightFieldCollider field(heights, kSide, kSide, 1.0f, 1.0f);
    field.Update(math::Vector3(5.0f, 1.0f, -3.0f), math::Quaternion::Identity());
    std::set<std::array<float, 3>> vertices;
    for (int row = 0; row < kSide; ++row) {
        for (int column = 0; column < kSide; ++column) {
            const math::Vector3 vertex = field.WorldVertex(column, row);
            vertices.insert({vertex.x, vertex.y, vertex.z});
        }
    }

    const physics::ColliderDebugView view{.cameraPosition = {5.0f, 20.0f, -3.0f}, .enabled = true};
    for (const math::Vector3& point : Endpoints(physics::BuildColliderDebugGeometry(field, view))) {
        EXPECT_TRUE(vertices.contains({point.x, point.y, point.z}));
    }
}

/// @brief Covers a distant height field with a coarse grid instead of a box.
TEST_F(ColliderDebugGeometryTest, CoversADistantHeightFieldWithACoarseGrid)
{
    constexpr int kSide = 65;
    std::vector<float> heights(static_cast<std::size_t>(kSide * kSide), 0.0f);
    physics::HeightFieldCollider field(heights, kSide, kSide, 1.0f, 1.0f);
    field.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const math::Vector3 center = field.GetAABB().Center();
    const physics::ColliderDebugView nearView{.cameraPosition = center + math::Vector3(0.0f, 2.0f, 0.0f), .enabled = true};
    const physics::ColliderDebugView farView{.cameraPosition = center + math::Vector3(0.0f, 300.0f, 0.0f), .enabled = true};
    const physics::ColliderDebugGeometry nearGeometry = physics::BuildColliderDebugGeometry(field, nearView);
    const physics::ColliderDebugGeometry farGeometry = physics::BuildColliderDebugGeometry(field, farView);

    // 遠くても外周と内側の格子が残る。どちらの線も、地形の端から端までの範囲を覆う。
    EXPECT_GT(farGeometry.outlineLineCount, 0u);
    EXPECT_GT(farGeometry.lines.size(), farGeometry.outlineLineCount);
    EXPECT_LT(farGeometry.lines.size(), nearGeometry.lines.size() / 4);
    const physics::AABB bounds = field.GetAABB();
    for (const float x : {bounds.min.x, bounds.max.x}) {
        const std::vector<math::Vector3> points = Endpoints(farGeometry);
        EXPECT_TRUE(std::any_of(points.begin(), points.end(), [&](const math::Vector3& point) {
            return std::abs(point.x - x) < testkit::kTolerance;
        }));
    }
}

/// @name 凸包

/// @brief Draws each convex hull edge only once.
TEST_F(ColliderDebugGeometryTest, DrawsEachConvexHullEdgeOnlyOnce)
{
    physics::ConvexHullCollider hull(CubePoints(1.0f));
    hull.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    const physics::ColliderDebugGeometry geometry = physics::BuildColliderDebugGeometry(hull);

    // 立方体の辺は 12 本。隣り合う面が共有する辺の重複と、平らな面を三角形へ割った線は、形の角ではないので出さない。
    EXPECT_EQ(geometry.lines.size(), kBoxEdgeCount);
    const std::vector<math::Vector3>& vertices = hull.GetWorldVertices();
    ASSERT_FALSE(geometry.lines.empty());

    const auto IndexOf = [&](const math::Vector3& point) {
        for (std::size_t i = 0; i < vertices.size(); ++i)
            if ((point - vertices[i]).LengthSq() < testkit::kEpsilon) {
                return static_cast<int>(i);
            }
        return -1;
    };

    std::set<std::pair<int, int>> seen;
    for (const physics::DebugLine& line : geometry.lines) {
        const int a = IndexOf(line.from);
        const int b = IndexOf(line.to);
        ASSERT_GE(a, 0);
        ASSERT_GE(b, 0);
        EXPECT_TRUE(seen.insert({ std::min(a, b), std::max(a, b) }).second);
    }
}

/// @brief Draws nothing for a hull without vertices.
TEST_F(ColliderDebugGeometryTest, DrawsNothingForAHullWithoutVertices)
{
    physics::ConvexHullCollider hull({});
    hull.Update(math::Vector3::ZERO, math::Quaternion::Identity());

    EXPECT_TRUE(physics::BuildColliderDebugGeometry(hull).lines.empty());
}

} /// @note namespace fbzz::tests
