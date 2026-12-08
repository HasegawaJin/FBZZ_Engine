/// @file    ControlPointOwnerAdapterTests.cpp
/// @brief   ControlPoint 共通アダプターが 3 系統の入力元を同じ形の記述と点列へ解決する契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>

#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/ControlPoints/ControlPointOwnerAdapter.hpp>
#include <Engine/Scene/ControlPoints/NavigationControlPoints.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <algorithm>
#include <cstdint>
#include <vector>

namespace fbzz::tests {
namespace {

class ControlPointOwnerAdapterTest : public testkit::Fixture {
protected:
    /// @brief TargetPoint を持つ GameObject を作り、その参照を返す。
    scene::GameObject& CreateTargetPoint(const char* name, const math::Vector3& position)
    {
        auto& target = m_scene.CreateGameObject(name);
        target.transform.position = position;
        target.AddComponent<scene::TargetPointComponent>();
        return target;
    }

    scene::ObjectReference ReferenceTo(const scene::GameObject& target) const
    {
        return {target.instanceId, target.GetID(), m_scene.GetRenderSceneGeneration()};
    }

    scene::Scene m_scene; ///< 各テストが所有者と TargetPoint を作る Scene。
};

/// @brief 入力元モードの性質は既知の 2 値だけが known になり、不正な保存値はどちらでもない。
TEST_F(ControlPointOwnerAdapterTest, TraitsClassifyKnownAndUnknownModes)
{
    const auto inlineTraits = scene::ControlPointSourceTraits::From(scene::ControlPointSourceMode::INLINE);
    EXPECT_TRUE(inlineTraits.known);
    EXPECT_TRUE(inlineTraits.inlineNumeric);
    EXPECT_FALSE(inlineTraits.targetObjects);

    const auto objectTraits = scene::ControlPointSourceTraits::From(scene::ControlPointSourceMode::POINT_OBJECTS);
    EXPECT_TRUE(objectTraits.known);
    EXPECT_FALSE(objectTraits.inlineNumeric);
    EXPECT_TRUE(objectTraits.targetObjects);

    const auto unknownTraits = scene::ControlPointSourceTraits::From(static_cast<scene::ControlPointSourceMode>(0xff));
    EXPECT_FALSE(unknownTraits.known);
    EXPECT_FALSE(unknownTraits.inlineNumeric);
    EXPECT_FALSE(unknownTraits.targetObjects);

    EXPECT_EQ(scene::ControlPointSourceTraits::ModeFor(true), scene::ControlPointSourceMode::POINT_OBJECTS);
    EXPECT_EQ(scene::ControlPointSourceTraits::ModeFor(false), scene::ControlPointSourceMode::INLINE);
}

/// @brief 数値指定の記述は点数を数値配列から取り、参照行を持たない。
TEST_F(ControlPointOwnerAdapterTest, DescribeInlineCountsNumericPointsWithoutRows)
{
    auto& owner = m_scene.CreateGameObject("Owner");
    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.waypoints = {{1.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f}};
    patrol.waypointBindings.resize(5);

    const auto view = scene::DescribeControlPointSource(patrol);
    EXPECT_EQ(view.kind, scene::ControlPointOwnerKind::PATROL);
    EXPECT_TRUE(view.traits.inlineNumeric);
    EXPECT_TRUE(view.hasRuntimeMode);
    EXPECT_EQ(view.pointCount, 3u);
    EXPECT_TRUE(view.rows.empty());
    EXPECT_TRUE(view.HasPoints());
}

/// @brief 参照指定の記述は行を順序と安定 ID のまま借用し、GUID で参照を照会できる。
TEST_F(ControlPointOwnerAdapterTest, DescribeObjectsKeepsRowOrderAndStableIds)
{
    auto& owner = m_scene.CreateGameObject("Owner");
    auto& first = CreateTargetPoint("First", {1.0f, 0.0f, 0.0f});
    auto& second = CreateTargetPoint("Second", {2.0f, 0.0f, 0.0f});
    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    patrol.waypoints = {{9.0f, 9.0f, 9.0f}};
    scene::NavMeshPatrolWaypointBinding firstBinding;
    firstBinding.id = 71;
    firstBinding.target = ReferenceTo(first);
    scene::NavMeshPatrolWaypointBinding secondBinding;
    secondBinding.id = 93;
    secondBinding.target = ReferenceTo(second);
    patrol.waypointBindings = {firstBinding, secondBinding};

    const auto view = scene::DescribeControlPointSource(patrol);
    EXPECT_TRUE(view.traits.targetObjects);
    EXPECT_EQ(view.pointCount, 2u);
    ASSERT_EQ(view.rows.size(), 2u);
    EXPECT_EQ(view.rows[0].stableId, 71u);
    EXPECT_EQ(view.rows[1].stableId, 93u);
    EXPECT_EQ(view.rows[0].target, &patrol.waypointBindings[0].target);
    EXPECT_EQ(view.rows[1].target, &patrol.waypointBindings[1].target);
    EXPECT_TRUE(view.ReferencesGuid(second.instanceId));
    EXPECT_FALSE(view.ReferencesGuid("not-a-point"));
}

/// @brief 不正な入力元モードは点を持たない扱いで、従来の判定と同じく HasPoints が偽になる。
TEST_F(ControlPointOwnerAdapterTest, DescribeUnknownModeHasNoPoints)
{
    auto& owner = m_scene.CreateGameObject("Owner");
    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.pointSourceMode = static_cast<scene::ControlPointSourceMode>(0xff);
    patrol.waypoints = {{1.0f, 0.0f, 0.0f}};
    patrol.waypointBindings.resize(1);

    const auto view = scene::DescribeControlPointSource(patrol);
    EXPECT_FALSE(view.traits.known);
    EXPECT_FALSE(view.HasPoints());
    EXPECT_TRUE(view.rows.empty());
}

/// @brief Water・Off-Mesh Link・LOD 中心の記述も同じ形になる。
TEST_F(ControlPointOwnerAdapterTest, DescribeCoversWaterLinkAndLodCenter)
{
    auto& owner = m_scene.CreateGameObject("Owner");
    auto& water = owner.AddComponent<scene::WaterComponent>();
    water.splinePoints.resize(4);
    water.pointBindings.resize(2);
    EXPECT_EQ(scene::DescribeControlPointSource(water).pointCount, 4u);
    water.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    EXPECT_EQ(scene::DescribeControlPointSource(water).pointCount, 2u);

    auto& link = owner.AddComponent<scene::NavMeshOffMeshLinkComponent>();
    link.startTarget.guid = "start";
    link.endTarget.guid = "end";
    auto linkView = scene::DescribeControlPointSource(link);
    EXPECT_EQ(linkView.pointCount, 2u);
    EXPECT_FALSE(linkView.hasRuntimeMode);
    EXPECT_TRUE(linkView.rows.empty());
    link.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    linkView = scene::DescribeControlPointSource(link);
    ASSERT_EQ(linkView.rows.size(), 2u);
    EXPECT_EQ(linkView.rows[0].stableId, 1u);
    EXPECT_EQ(linkView.rows[1].stableId, 2u);
    EXPECT_TRUE(linkView.ReferencesGuid("end"));

    auto& lod = owner.AddComponent<scene::LODGroupComponent>();
    EXPECT_EQ(scene::DescribeControlPointSource(lod).pointCount, 0u);
    lod.centerSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    lod.centerTarget.guid = "center";
    const auto lodView = scene::DescribeControlPointSource(lod);
    EXPECT_EQ(lodView.pointCount, 1u);
    EXPECT_TRUE(lodView.ReferencesGuid("center"));
}

/// @brief 数値の巡回点は元の順序のまま世界座標で解決され、参照を持たない。
TEST_F(ControlPointOwnerAdapterTest, ResolvePatrolInlinePreservesOrder)
{
    auto& owner = m_scene.CreateGameObject("Patrol");
    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.waypoints = {{3.0f, 1.0f, -2.0f}, {8.0f, 0.0f, 4.0f}, {-1.0f, 2.0f, 0.0f}};

    const auto list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), patrol,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    ASSERT_TRUE(list.valid);
    EXPECT_EQ(list.space, scene::ControlPointPositionSpace::WORLD);
    ASSERT_EQ(list.points.size(), 3u);
    for (std::size_t index = 0; index < list.points.size(); ++index) {
        EXPECT_EQ(list.points[index].stableId, static_cast<std::uint32_t>(index + 1));
        EXPECT_EQ(list.points[index].target, nullptr);
        EXPECT_VEC3_NEAR(list.points[index].position, patrol.waypoints[index], testkit::kTolerance);
    }
}

/// @brief 参照の巡回点は行の並べ替えに追従し、各点が元の参照行を指す。
TEST_F(ControlPointOwnerAdapterTest, ResolvePatrolObjectsFollowsRowOrder)
{
    auto& owner = m_scene.CreateGameObject("Patrol");
    auto& first = CreateTargetPoint("First", {2.0f, 0.0f, 1.0f});
    auto& second = CreateTargetPoint("Second", {9.0f, 3.0f, -4.0f});
    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    scene::NavMeshPatrolWaypointBinding firstBinding;
    firstBinding.id = 71;
    firstBinding.target = ReferenceTo(first);
    scene::NavMeshPatrolWaypointBinding secondBinding;
    secondBinding.id = 93;
    secondBinding.target = ReferenceTo(second);
    patrol.waypointBindings = {firstBinding, secondBinding};
    scene::FlushWorldTransforms(m_scene);

    auto list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), patrol,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    ASSERT_TRUE(list.valid);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_EQ(list.points[0].stableId, 71u);
    EXPECT_EQ(list.points[0].target, &patrol.waypointBindings[0].target);
    EXPECT_VEC3_NEAR(list.points[0].position, first.transform.worldPosition, testkit::kTolerance);

    std::reverse(patrol.waypointBindings.begin(), patrol.waypointBindings.end());
    list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), patrol,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    ASSERT_TRUE(list.valid);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_EQ(list.points[0].stableId, 93u);
    EXPECT_VEC3_NEAR(list.points[0].position, second.transform.worldPosition, testkit::kTolerance);
    EXPECT_EQ(list.points[1].stableId, 71u);
}

/// @brief 参照が 1 件でも欠けると全体が無効になり、部分的な点列を返さない。既存の解決結果と一致する。
TEST_F(ControlPointOwnerAdapterTest, ResolvePatrolMissingReferenceInvalidatesWholeList)
{
    auto& owner = m_scene.CreateGameObject("Patrol");
    auto& present = CreateTargetPoint("Present", {1.0f, 0.0f, 0.0f});
    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();
    patrol.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    scene::NavMeshPatrolWaypointBinding validBinding;
    validBinding.id = 10;
    validBinding.target = ReferenceTo(present);
    scene::NavMeshPatrolWaypointBinding missingBinding;
    missingBinding.id = 11;
    missingBinding.target.guid = "missing-waypoint";
    patrol.waypointBindings = {validBinding, missingBinding};
    scene::FlushWorldTransforms(m_scene);

    const auto legacy = scene::ResolveNavMeshPatrolPoints(m_scene, owner.GetID(), patrol,
        scene::ControlPointReadContext::AUTHORING);
    const auto list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), patrol,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    EXPECT_FALSE(list.valid);
    EXPECT_TRUE(list.points.empty());
    EXPECT_EQ(list.valid, legacy.valid);
    EXPECT_EQ(list.inputSignature, legacy.inputSignature);
}

/// @brief 空の巡回点は既存の解決結果と同じ有効性になり、点を返さない。
TEST_F(ControlPointOwnerAdapterTest, ResolvePatrolEmptyMatchesLegacySnapshot)
{
    auto& owner = m_scene.CreateGameObject("Patrol");
    auto& patrol = owner.AddComponent<scene::NavMeshPatrolComponent>();

    const auto legacy = scene::ResolveNavMeshPatrolPoints(m_scene, owner.GetID(), patrol,
        scene::ControlPointReadContext::RUNTIME);
    const auto list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), patrol,
        scene::ControlPointResolveIntent::RUNTIME_READ);
    EXPECT_EQ(list.valid, legacy.valid);
    EXPECT_TRUE(list.points.empty());
}

/// @brief スプラインの数値点と参照点は、どちらも所有者ローカルの同じ形で並ぶ。
TEST_F(ControlPointOwnerAdapterTest, ResolveSplineInlineAndObjectsShareOneShape)
{
    auto& owner = m_scene.CreateGameObject("Spline");
    auto& first = CreateTargetPoint("First", {1.0f, 0.0f, 0.0f});
    auto& second = CreateTargetPoint("Second", {3.0f, 0.0f, 0.0f});
    first.SetParent(owner);
    second.SetParent(owner);
    first.transform.position = {1.0f, 0.0f, 0.0f};
    second.transform.position = {3.0f, 0.0f, 0.0f};
    auto& spline = owner.AddComponent<scene::SplineComponent>();
    spline.points = {{0.0f, 0.0f, 0.0f}, {5.0f, 0.0f, 0.0f}};
    scene::FlushWorldTransforms(m_scene);

    auto list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), spline,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    ASSERT_TRUE(list.valid);
    EXPECT_EQ(list.space, scene::ControlPointPositionSpace::OWNER_LOCAL);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_EQ(list.points[0].stableId, 1u);
    EXPECT_EQ(list.points[0].target, nullptr);
    EXPECT_VEC3_NEAR(list.points[1].position, (math::Vector3{5.0f, 0.0f, 0.0f}), testkit::kTolerance);

    spline.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    spline.pointBindings = {{41, ReferenceTo(first)}, {8, ReferenceTo(second)}};
    list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), spline,
        scene::ControlPointResolveIntent::AUTHORING_INPUT);
    ASSERT_TRUE(list.valid);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_EQ(list.points[0].stableId, 41u);
    EXPECT_EQ(list.points[1].stableId, 8u);
    EXPECT_EQ(list.points[0].target, &spline.pointBindings[0].target);
    EXPECT_VEC3_NEAR(list.points[0].position, (math::Vector3{1.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(list.points[1].position, (math::Vector3{3.0f, 0.0f, 0.0f}), testkit::kTolerance);

    // 参照先が TargetPoint でなくなると、全体が無効で点は空になる。
    second.RemoveComponent<scene::TargetPointComponent>();
    list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), spline,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    EXPECT_FALSE(list.valid);
    EXPECT_TRUE(list.points.empty());
}

/// @brief Line は座標系を points の空間に反映し、数値指定の ID は 1 始まり、参照指定は行の ID を使う。
TEST_F(ControlPointOwnerAdapterTest, ResolveLineReportsSpaceAndStableIds)
{
    auto& owner = m_scene.CreateGameObject("Line");
    owner.transform.position = {10.0f, 0.0f, 0.0f};
    auto& first = CreateTargetPoint("First", {1.0f, 0.0f, 0.0f});
    auto& second = CreateTargetPoint("Second", {3.0f, 0.0f, 0.0f});
    first.SetParent(owner);
    second.SetParent(owner);
    first.transform.position = {1.0f, 0.0f, 0.0f};
    second.transform.position = {3.0f, 0.0f, 0.0f};
    scene::FlushWorldTransforms(m_scene);

    auto& line = owner.AddComponent<scene::LineRendererComponent>();
    line.points = {{0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
    auto list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), line,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    ASSERT_TRUE(list.valid);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_EQ(list.points[0].stableId, 1u);
    EXPECT_EQ(list.points[1].stableId, 2u);

    line.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    line.pointBindings = {{41, ReferenceTo(first)}, {8, ReferenceTo(second)}};
    list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), line,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    ASSERT_TRUE(list.valid);
    EXPECT_EQ(list.space, scene::ControlPointPositionSpace::OWNER_LOCAL);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_EQ(list.points[0].stableId, 41u);
    EXPECT_EQ(list.points[1].stableId, 8u);
    EXPECT_VEC3_NEAR(list.points[1].position, (math::Vector3{3.0f, 0.0f, 0.0f}), testkit::kTolerance);

    line.space = scene::LineSpace::World;
    list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), line,
        scene::ControlPointResolveIntent::AUTHORING_READ);
    ASSERT_TRUE(list.valid);
    EXPECT_EQ(list.space, scene::ControlPointPositionSpace::WORLD);
    EXPECT_VEC3_NEAR(list.points[0].position, (math::Vector3{11.0f, 0.0f, 0.0f}), testkit::kTolerance);
}

/// @brief Off-Mesh Link は数値でも参照でも始点・終点の 2 点を世界座標で返す。
TEST_F(ControlPointOwnerAdapterTest, ResolveOffMeshLinkReturnsStartThenEnd)
{
    auto& owner = m_scene.CreateGameObject("Link");
    auto& start = CreateTargetPoint("Start", {1.0f, 0.0f, 0.0f});
    auto& end = CreateTargetPoint("End", {5.0f, 0.0f, 2.0f});
    auto& link = owner.AddComponent<scene::NavMeshOffMeshLinkComponent>();
    link.startPoint = {-1.0f, 0.0f, 0.0f};
    link.endPoint = {-5.0f, 0.0f, 0.0f};
    scene::FlushWorldTransforms(m_scene);

    auto list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), link,
        scene::ControlPointResolveIntent::RUNTIME_READ);
    ASSERT_TRUE(list.valid);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_VEC3_NEAR(list.points[0].position, link.startPoint, testkit::kTolerance);
    EXPECT_EQ(list.points[0].target, nullptr);

    link.pointSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    link.startTarget = ReferenceTo(start);
    link.endTarget = ReferenceTo(end);
    list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), link,
        scene::ControlPointResolveIntent::RUNTIME_READ);
    ASSERT_TRUE(list.valid);
    ASSERT_EQ(list.points.size(), 2u);
    EXPECT_EQ(list.points[0].stableId, 1u);
    EXPECT_EQ(list.points[1].stableId, 2u);
    EXPECT_EQ(list.points[0].target, &link.startTarget);
    EXPECT_VEC3_NEAR(list.points[1].position, end.transform.worldPosition, testkit::kTolerance);

    // 終点の参照が欠けると両端とも返さない。
    link.endTarget.guid = "missing-end";
    list = scene::ResolveOwnerControlPoints(m_scene, owner.GetID(), link,
        scene::ControlPointResolveIntent::RUNTIME_READ);
    EXPECT_FALSE(list.valid);
    EXPECT_TRUE(list.points.empty());
}

/// @brief LOD 中心は数値指定なら所有者の原点、参照指定なら TargetPoint の位置を返し、欠落は無効にする。
TEST_F(ControlPointOwnerAdapterTest, ResolveLodCenterFollowsSourceAndRejectsMissingTargets)
{
    auto& owner = m_scene.CreateGameObject("Lod");
    owner.transform.position = {4.0f, 5.0f, 6.0f};
    auto& marker = CreateTargetPoint("Marker", {-3.0f, 0.0f, 2.0f});
    auto& plain = m_scene.CreateGameObject("Plain");
    auto& group = owner.AddComponent<scene::LODGroupComponent>();
    scene::FlushWorldTransforms(m_scene);

    math::Vector3 center{};
    ASSERT_TRUE(scene::ResolveLODGroupCenter(m_scene, owner, group, center));
    EXPECT_VEC3_NEAR(center, owner.transform.worldPosition, testkit::kTolerance);

    group.centerSourceMode = scene::ControlPointSourceMode::POINT_OBJECTS;
    group.centerTarget = ReferenceTo(marker);
    ASSERT_TRUE(scene::ResolveLODGroupCenter(m_scene, owner, group, center));
    EXPECT_VEC3_NEAR(center, marker.transform.worldPosition, testkit::kTolerance);

    group.centerTarget = ReferenceTo(plain);
    EXPECT_FALSE(scene::ResolveLODGroupCenter(m_scene, owner, group, center));

    group.centerTarget = {};
    EXPECT_FALSE(scene::ResolveLODGroupCenter(m_scene, owner, group, center));

    group.centerSourceMode = static_cast<scene::ControlPointSourceMode>(0xff);
    EXPECT_FALSE(scene::ResolveLODGroupCenter(m_scene, owner, group, center));
}

} // namespace
} // namespace fbzz::tests
