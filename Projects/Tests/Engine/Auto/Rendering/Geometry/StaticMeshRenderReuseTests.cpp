/// @file    StaticMeshRenderReuseTests.cpp
/// @brief   静的Meshの再利用・通知・公開フィールド照合とsnapshotの独立性を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-23
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include "../../../Fixtures/StaticMeshRenderReuseFixture.hpp"
#include "../../../../../Engine/src/Rendering/Extraction/Lighting/RenderShadowPreparation.hpp"
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <cmath>

namespace fbzz::tests {
/// @brief 入力が変わらない形状を再利用し、変化した形状だけを再構築する。
TEST_F(StaticMeshRenderReuseTest, ReusesUnchangedGeometryAndRebuildsOnlyChangedInputs)
{
    auto& first = Object(m_scene);
    auto& second = Object(m_scene);
    const auto original = Extract(100);
    EXPECT_EQ(Rebuilds(), 2u);

    const auto unchanged = Extract(101);
    EXPECT_EQ(Rebuilds(), 0u);
    ASSERT_EQ(unchanged.items.size(), 2u);
    EXPECT_VEC3_NEAR(unchanged.items[0].Geometry().boundsCenter, (math::Vector3{1, 0, 0}), testkit::kTolerance);
    first.transform.SetWorldPosition({2, first.transform.worldPosition.y, first.transform.worldPosition.z});
    scene::InvalidateCachedMeshInputs(m_scene, first.GetID());
    const auto notified = Extract(102);
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_FLOAT_EQ(notified.Objects()[0].world.m[0][3], 2);
    EXPECT_EQ(notified.items[1].Geometry().vertexBuffer, m_mesh.vertexBuffer);

    second.transform.worldPosition = {7, 0, 0};
    const auto changed = Extract(103);
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_VEC3_NEAR(changed.items[1].Geometry().boundsCenter, (math::Vector3{8, 0, 0}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(original.items[1].Geometry().boundsCenter, (math::Vector3{1, 0, 0}), testkit::kTolerance);
}

/// @brief Scene 境界にコンポーネントの所属変更と地形高さの直接書き込みを反映する。
TEST_F(StaticMeshRenderReuseTest, SceneBoundsObserveTypeMembershipAndDirectTerrainHeightWrites)
{
    const auto bounds = [&] { return scene::shadow_preparation_detail::ResolveSceneBounds(m_scene, Layer::Everything); };
    EXPECT_FALSE(bounds().valid);
    m_mesh.boundsCenter = {0.5f, 0, 0.5f};
    m_mesh.boundsRadius = 1;
    auto& object = Object(m_scene);
    object.transform.worldPosition = {-0.5f, 0, -0.5f};
    const auto staticOnly = bounds();
    ASSERT_TRUE(staticOnly.valid);
    EXPECT_VEC3_NEAR(staticOnly.center, math::Vector3::ZERO, testkit::kTolerance);
    EXPECT_FLOAT_EQ(staticOnly.radius, 1);
    auto& terrain = object.AddComponent<scene::TerrainComponent>();
    terrain.columns = terrain.rows = 3;
    terrain.cellSize = 0.5f;
    terrain.maxHeight = 2;
    terrain.heightData.assign(terrain.VertexCount(), 0.0f);
    EXPECT_FLOAT_EQ(bounds().radius, 1);
    const auto revision = terrain.surfaceRevision;
    terrain.heightData.front() = -1;
    terrain.heightData.back() = 1;
    const auto edited = bounds();
    EXPECT_EQ(terrain.surfaceRevision, revision);
    ASSERT_TRUE(edited.valid);
    EXPECT_VEC3_NEAR(edited.center, math::Vector3::ZERO, testkit::kTolerance);
    EXPECT_NEAR(edited.radius, std::sqrt(4.5f), testkit::kTolerance);
    object.RemoveComponent<scene::TerrainComponent>();
    EXPECT_FLOAT_EQ(bounds().radius, 1);
    object.RemoveComponent<scene::MeshRenderer>();
    EXPECT_FALSE(bounds().valid);
    object.AddComponent<scene::MeshRenderer>().mesh = &m_mesh;
    EXPECT_FLOAT_EQ(bounds().radius, 1);
    const auto retired = object.GetID();
    ASSERT_TRUE(m_scene.DestroyGameObject(retired));
    EXPECT_FALSE(bounds().valid);
    Object(m_scene).transform.worldPosition = {9.5f, 0, -0.5f};
    const auto replacement = bounds();
    ASSERT_TRUE(replacement.valid);
    EXPECT_VEC3_NEAR(replacement.center, (math::Vector3{10, 0, 0}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(replacement.radius, 1);
}

/// @brief Scene 境界は現在のレイヤー、階層のアクティブ状態、レンダラーの有効状態に従う。
TEST_F(StaticMeshRenderReuseTest, SceneBoundsRespectCurrentLayerActivationAndRendererEnabledState)
{
    auto& object = Object(m_scene);
    object.layer = 3;
    const auto bounds = [&](LayerMask mask) { return scene::shadow_preparation_detail::ResolveSceneBounds(m_scene, mask); };
    const LayerMask selected = uint32_t{1} << 3;
    EXPECT_FALSE(bounds(uint32_t{1} << 4).valid);
    ASSERT_TRUE(bounds(selected).valid);
    auto& mesh = *object.GetComponent<scene::MeshRenderer>();
    mesh.enabled = false;
    EXPECT_FALSE(bounds(selected).valid);
    mesh.enabled = true;
    auto& parent = m_scene.CreateGameObject("Bounds parent");
    object.SetParent(parent);
    parent.SetActive(false);
    EXPECT_FALSE(bounds(selected).valid);
    parent.SetActive(true);
    ASSERT_TRUE(bounds(selected).valid);
    object.layer = 4;
    EXPECT_FALSE(bounds(selected).valid);
    EXPECT_TRUE(bounds(uint32_t{1} << 4).valid);
}

/// @brief 静的メッシュの差し替えと境界球の変更を、同じビューの影範囲に反映する。
TEST_F(StaticMeshRenderReuseTest, ShadowBoundsInvalidateWhenMeshInputChanges)
{
    constexpr math::Vector3 REPLACEMENT_CENTER{4, 0, 0};
    constexpr float REPLACEMENT_RADIUS = 3.0f;
    constexpr math::Vector3 EDITED_CENTER{7, 0, 0};
    constexpr float EDITED_RADIUS = 5.0f;
    renderer::Mesh replacement;
    replacement.boundsCenter = REPLACEMENT_CENTER;
    replacement.boundsRadius = REPLACEMENT_RADIUS;
    scene::Scene owner;
    auto& object = Object(owner);
    auto& component = *object.GetComponent<scene::MeshRenderer>();
    const auto resolve = [&] {
        return scene::shadow_preparation_detail::ResolveSceneBounds(owner, Layer::Everything);
    };
    ASSERT_TRUE(resolve().valid);

    component.mesh = &replacement;
    const auto replaced = resolve();
    EXPECT_VEC3_NEAR(replaced.center, REPLACEMENT_CENTER, testkit::kTolerance);
    EXPECT_FLOAT_EQ(replaced.radius, REPLACEMENT_RADIUS);

    replacement.boundsCenter = EDITED_CENTER;
    replacement.boundsRadius = EDITED_RADIUS;
    const auto edited = resolve();
    EXPECT_VEC3_NEAR(edited.center, EDITED_CENTER, testkit::kTolerance);
    EXPECT_FLOAT_EQ(edited.radius, EDITED_RADIUS);

    replacement.isSkinned = true;
    EXPECT_FALSE(resolve().valid);
    replacement.isSkinned = false;
    EXPECT_TRUE(resolve().valid);
}

/// @brief 異なる描画種別が混在しても、Scene 順で境界を合成する。
TEST_F(StaticMeshRenderReuseTest, SceneBoundsKeepMixedRendererSceneOrder)
{
    m_mesh.boundsCenter = math::Vector3::ZERO;
    m_mesh.boundsRadius = 1;
    Object(m_scene);
    auto& terrainObject = m_scene.CreateGameObject("Middle terrain");
    auto& terrain = terrainObject.AddComponent<scene::TerrainComponent>();
    terrain.columns = terrain.rows = 2;
    terrain.cellSize = std::sqrt(2.0f);
    terrain.maxHeight = 1;
    terrain.heightData = {0, 0, 0, 0};
    terrainObject.transform.worldPosition = {4 - terrain.cellSize * 0.5f, 0, -terrain.cellSize * 0.5f};
    Object(m_scene).transform.worldPosition = {0, 4, 0};
    const auto bounds = scene::shadow_preparation_detail::ComputeSceneBounds(m_scene, Layer::Everything);
    ASSERT_TRUE(bounds.valid);
    EXPECT_VEC3_NEAR(bounds.center, (math::Vector3{1.4472136f, 1.1055728f, 0}), testkit::kTolerance);
    EXPECT_NEAR(bounds.radius, 4.236068f, testkit::kTolerance);
}

/// @brief 動的境界が変わっても、合成結果が前回の値に戻った後は静的境界をもう一度合成しない。
TEST_F(StaticMeshRenderReuseTest, ChangedTerrainInsideExistingBoundsReusesRemainingShadowBounds)
{
    m_mesh.boundsRadius = 40.0f;
    Object(m_scene);
    auto& terrainObject = m_scene.CreateGameObject("Terrain");
    auto& terrain = terrainObject.AddComponent<scene::TerrainComponent>();
    terrain.columns = terrain.rows = 2;
    terrain.cellSize = 1.0f;
    terrain.maxHeight = 1.0f;
    terrain.heightData = {0.0f, 0.0f, 0.0f, 0.0f};
    Object(m_scene).transform.worldPosition = {100.0f, 0.0f, 0.0f};
    const auto before = scene::shadow_preparation_detail::ResolveSceneBounds(m_scene, Layer::Everything);
    ASSERT_TRUE(before.valid);

    terrain.heightData.back() = 1.0f;
    ++terrain.surfaceRevision;
    profiler::Profiler::BeginFrame();
    const auto refreshed = scene::shadow_preparation_detail::ResolveSceneBounds(m_scene, Layer::Everything);
    profiler::Profiler::EndFrame();
    const auto& records = profiler::Profiler::GetLastFrameRecords();
    EXPECT_TRUE(std::any_of(records.begin(), records.end(), [](const auto& record) {
        return std::string_view(record.name) == "RenderSystem::ReuseShadowBoundsTail";
    }));
    const auto uncached = scene::shadow_preparation_detail::ComputeSceneBounds(m_scene, Layer::Everything);
    EXPECT_VEC3_NEAR(refreshed.center, uncached.center, 0.0f);
    EXPECT_FLOAT_EQ(refreshed.radius, uncached.radius);
    EXPECT_EQ(refreshed.terrainRevision, uncached.terrainRevision);
    EXPECT_NE(refreshed.terrainRevision, before.terrainRevision);
}

/// @brief 静的な影の境界は変更がないフレームで候補を走査せず、姿勢変更後に再集計する。
TEST_F(StaticMeshRenderReuseTest, UnchangedShadowBoundsSkipStaticCandidates)
{
    auto& object = Object(m_scene);
    const auto resolve = [&](LayerMask mask = Layer::Everything) {
        profiler::Profiler::BeginFrame();
        const auto bounds = scene::shadow_preparation_detail::ResolveSceneBounds(m_scene, mask);
        profiler::Profiler::EndFrame();
        return bounds;
    };

    const auto initial = resolve();
    ASSERT_TRUE(initial.valid);
    EXPECT_EQ(SampleCount("Scene::RendererCandidates"), 1u);

    const auto unchanged = resolve();
    EXPECT_EQ(SampleCount("Scene::RendererCandidates"), 0u);
    EXPECT_VEC3_NEAR(unchanged.center, initial.center, testkit::kTolerance);
    EXPECT_FLOAT_EQ(unchanged.radius, initial.radius);

    ASSERT_TRUE(resolve(Layer::Mask(0)).valid);
    EXPECT_EQ(SampleCount("Scene::RendererCandidates"), 1u);
    ASSERT_TRUE(resolve().valid);
    EXPECT_EQ(SampleCount("Scene::RendererCandidates"), 0u);

    constexpr math::Vector3 MOVED_POSITION{10, 0, 0};
    object.transform.worldPosition = MOVED_POSITION;
    const auto moved = resolve();
    EXPECT_EQ(SampleCount("Scene::RendererCandidates"), 1u);
    EXPECT_VEC3_NEAR(moved.center, initial.center + MOVED_POSITION, testkit::kTolerance);

    const auto settled = resolve();
    EXPECT_EQ(SampleCount("Scene::RendererCandidates"), 0u);
    EXPECT_VEC3_NEAR(settled.center, moved.center, testkit::kTolerance);
}

/// @brief 静的・スキン付き・地形の境界が同じ Entity 内で変化しても、Scene 順の全再計算と一致する。
TEST_F(StaticMeshRenderReuseTest, MixedComponentsRefreshLiveShadowBoundsInSceneOrder)
{
    asset::Model model;
    auto skinMesh = std::make_unique<renderer::Mesh>();
    skinMesh->isSkinned = true;
    skinMesh->boundsRadius = 1;
    model.meshes.push_back(std::move(skinMesh));
    scene::Scene owner;
    auto& mixed = Object(owner);
    auto& skin = mixed.AddComponent<scene::SkinnedMeshRenderer>();
    skin.model = &model;
    auto& animator = mixed.AddComponent<scene::AnimatorComponent>();
    animator.skinnedBoundsCenter = {0, 0, 9};
    animator.skinnedBoundsRadius = 1;
    auto& terrain = mixed.AddComponent<scene::TerrainComponent>();
    terrain.columns = terrain.rows = 2;
    terrain.cellSize = 1;
    terrain.maxHeight = 32;
    terrain.heightData = {0, 0, 0, 0};
    terrain.surfaceRevision = 7;
    Object(owner).transform.worldPosition = {12, 0, 0};

    namespace shadows = scene::shadow_preparation_detail;
    const auto verify = [&] {
        const auto actual = shadows::ResolveSceneBounds(owner, Layer::Everything);
        const auto full = shadows::ComputeSceneBounds(owner, Layer::Everything);
        EXPECT_TRUE(actual.valid);
        EXPECT_EQ(actual.valid, full.valid);
        EXPECT_EQ(actual.center.x, full.center.x);
        EXPECT_EQ(actual.center.y, full.center.y);
        EXPECT_EQ(actual.center.z, full.center.z);
        EXPECT_EQ(actual.radius, full.radius);
        EXPECT_EQ(actual.terrainRevision, full.terrainRevision);
        return actual;
    };

    const auto first = verify();
    EXPECT_NE(first.terrainRevision, 0u);
    verify();
    // スキン付きメッシュと地形を同一 Entity に保ち、通知なしの動的入力を連続ビューで更新する。
    animator.skinnedBoundsCenter.z = 24;
    const auto movedPose = verify();
    EXPECT_GT(movedPose.radius, first.radius);
    terrain.heightData.back() = 1;
    const auto editedHeight = verify();
    EXPECT_GT(editedHeight.radius, movedPose.radius);
    EXPECT_EQ(editedHeight.terrainRevision, first.terrainRevision);
    skin.enabled = false;
    mixed.RemoveComponent<scene::TerrainComponent>();
    const auto staticOnly = verify();
    EXPECT_LT(staticOnly.radius, editedHeight.radius);
    EXPECT_EQ(staticOnly.terrainRevision, 0u);
}

/// @brief 通知なしの姿勢、メッシュ、表示設定の直接編集を反映する。
TEST_F(StaticMeshRenderReuseTest, ObservesRawPoseMeshAndPresentationWritesWithoutNotifications)
{
    auto& object = Object(m_scene);
    const auto original = Extract(10);
    object.transform.position = {90, 0, 0};
    object.transform.worldPosition = {3, 4, 5};
    object.transform.worldScale = {-2, 3, 1};
    object.layer = 7;
    auto& mesh = *object.GetComponent<scene::MeshRenderer>();
    mesh.castShadows = false;
    mesh.lodVisible = false;
    mesh.lodDither = 0.25f;
    const auto moved = Extract(11);
    ASSERT_EQ(moved.Objects().size(), 1u);
    const auto& value = moved.Objects()[0];
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_VEC3_NEAR(value.boundsCenter, (math::Vector3{1, 4, 5}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(value.boundsRadius, 6);
    EXPECT_FLOAT_EQ(value.worldInvTranspose.m[0][0], -0.5f);
    EXPECT_NEAR(value.worldInvTranspose.m[1][1], 1.0f / 3, testkit::kTolerance);
    EXPECT_VEC3_NEAR(value.sortPosition, (math::Vector3{90, 0, 0}), testkit::kTolerance);
    EXPECT_EQ(value.layer, 7u);
    EXPECT_FALSE(value.castShadows);
    EXPECT_FALSE(value.lodVisible);
    EXPECT_FLOAT_EQ(value.lodDither, 0.25f);
    EXPECT_VEC3_NEAR(original.items[0].Geometry().boundsCenter, (math::Vector3{1, 0, 0}), testkit::kTolerance);

    m_mesh.vertexBuffer.gen = 9;
    m_mesh.indexBuffer = {52, 7};
    m_mesh.vertexCount = 10;
    m_mesh.indexCount = 12;
    m_mesh.boundsCenter = {0, 1, 0};
    m_mesh.boundsRadius = 4;
    m_mesh.boundsExtents = {0.01f, 4, 4};
    const auto edited = Extract(12);
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_EQ(edited.items[0].Geometry().vertexBuffer, m_mesh.vertexBuffer);
    EXPECT_EQ(edited.items[0].Geometry().indexBuffer, m_mesh.indexBuffer);
    EXPECT_EQ(edited.items[0].Geometry().vertexCount, 10u);
    EXPECT_EQ(edited.items[0].Geometry().indexCount, 12u);
    EXPECT_VEC3_NEAR(edited.items[0].Geometry().boundsCenter, (math::Vector3{3, 7, 5}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(edited.items[0].Geometry().boundsRadius, 12);
    EXPECT_FALSE(edited.items[0].Geometry().reliableOccluder);
    EXPECT_TRUE(original.items[0].Geometry().reliableOccluder);
}

/// @brief 回転後の境界を再構築し、スキン付きのメッシュ入力を区別する。
TEST_F(StaticMeshRenderReuseTest, RebuildsRotatedBoundsAndSeparatesSkinnedMeshInputs)
{
    auto& object = Object(m_scene);
    (void)Extract(1);
    object.transform.worldRotation = math::Quaternion::FromAxisAngle(math::Vector3::UP, math::PI);
    const auto rotated = Extract(2);
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_VEC3_NEAR(rotated.items[0].Geometry().boundsCenter, (math::Vector3{-1, 0, 0}), testkit::kTolerance);
    (void)Extract(3);
    EXPECT_EQ(Rebuilds(), 0u);
    m_mesh.isSkinned = true;
    EXPECT_TRUE(Extract(4).Objects().empty());
    m_mesh.isSkinned = false;
    const auto restored = Extract(5);
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_VEC3_NEAR(restored.items[0].Geometry().boundsCenter, (math::Vector3{-1, 0, 0}), testkit::kTolerance);
}

/// @brief 回転と非一様スケールの後も箱が形状に沿い、再構築・再利用・連続移動のどの経路でも同じ大きさになる。
TEST_F(StaticMeshRenderReuseTest, ExtractsWorldBoxExtentsOnEveryStaticPath)
{
    m_mesh.boundsExtents = {3, 0.5f, 1};
    m_mesh.boundsRadius = m_mesh.boundsExtents.Length();
    auto& object = Object(m_scene);
    object.transform.worldScale = {2, 1, 1};
    object.transform.worldRotation = math::Quaternion::FromAxisAngle(math::Vector3::UP, math::PI * 0.5f);
    const math::Vector3 expected{1, 0.5f, 6};

    const auto rebuilt = Extract(1);
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_VEC3_NEAR(rebuilt.Objects()[0].boundsExtents, expected, testkit::kTolerance);
    const auto reused = Extract(2);
    EXPECT_EQ(Rebuilds(), 0u);
    EXPECT_VEC3_NEAR(reused.Objects()[0].boundsExtents, expected, testkit::kTolerance);

    // 2 フレーム続けて動くと、キャッシュへ書き戻さない経路に切り替わる。
    object.transform.worldPosition = {1, 0, 0};
    (void)Extract(3);
    object.transform.worldPosition = {2, 0, 0};
    const auto moving = Extract(4);
    EXPECT_EQ(Rebuilds(), 0u);
    EXPECT_VEC3_NEAR(moving.Objects()[0].boundsExtents, expected, testkit::kTolerance);
}

/// @brief 箱が未計算、または境界球だけが広げられたメッシュでは、箱を未確定にして境界球の判定へ任せる。
TEST_F(StaticMeshRenderReuseTest, LeavesBoxExtentsUnknownWhenTheyDoNotReachTheSphere)
{
    (void)Object(m_scene);
    m_mesh.boundsRadius = 2;
    uint64_t frame = 1;
    for (const auto& extents : {math::Vector3{}, math::Vector3{1, 1, 1}}) {
        SCOPED_TRACE(extents.x);
        m_mesh.boundsExtents = extents;
        const auto snapshot = Extract(frame++);
        EXPECT_EQ(snapshot.Objects()[0].boundsExtents, renderer::UNKNOWN_BOUNDS_EXTENTS);
    }
}

/// @brief 再利用時も前回のワールド変換を進め、フレーム欠落時に初期化する。
TEST_F(StaticMeshRenderReuseTest, AdvancesPreviousWorldOnReuseAndResetsAfterMissingFrames)
{
    auto& object = Object(m_scene);
    (void)Extract(20);
    object.transform.SetWorldPosition({5, object.transform.worldPosition.y, object.transform.worldPosition.z});
    const auto moved = Extract(21);
    EXPECT_FLOAT_EQ(moved.Objects()[0].previousWorld.m[0][3], 0);
    const auto stable = Extract(22);
    EXPECT_EQ(Rebuilds(), 0u);
    EXPECT_FLOAT_EQ(stable.Objects()[0].previousWorld.m[0][3], 5);
    object.transform.SetWorldPosition({9, object.transform.worldPosition.y, object.transform.worldPosition.z});
    const auto sameFrame = Extract(22);
    EXPECT_FLOAT_EQ(sameFrame.Objects()[0].world.m[0][3], 9);
    EXPECT_FLOAT_EQ(sameFrame.Objects()[0].previousWorld.m[0][3], 5);
    const auto gap = Extract(30);
    EXPECT_EQ(Rebuilds(), 0u);
    EXPECT_FLOAT_EQ(gap.Objects()[0].previousWorld.m[0][3], 9);
}

/// @brief コンポーネント、Entity、Scene の寿命を区別する。
TEST_F(StaticMeshRenderReuseTest, SeparatesComponentEntityAndSceneLifetimes)
{
    auto& object = Object(m_scene);
    const auto id = object.GetID();
    const auto retained = Extract(1);
    object.RemoveComponent<scene::MeshRenderer>();
    object.AddComponent<scene::MeshRenderer>().mesh = &m_mesh;
    (void)Extract(2);
    EXPECT_EQ(Rebuilds(), 1u);
    ASSERT_TRUE(m_scene.DestroyGameObject(id));
    auto& replacement = Object(m_scene);
    replacement.transform.worldPosition = {-8, 0, 0};
    const auto replaced = Extract(3);
    ASSERT_EQ(replaced.Objects().size(), 1u);
    EXPECT_EQ(replaced.Objects()[0].sourceGeneration, replacement.GetID().generation);
    EXPECT_VEC3_NEAR(replaced.items[0].Geometry().boundsCenter, (math::Vector3{-7, 0, 0}), testkit::kTolerance);
    m_scene.Clear();
    Object(m_scene).transform.worldPosition = {20, 0, 0};
    const auto cleared = Extract(4);
    EXPECT_VEC3_NEAR(cleared.items[0].Geometry().boundsCenter, (math::Vector3{21, 0, 0}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(retained.items[0].Geometry().boundsCenter, (math::Vector3{1, 0, 0}), testkit::kTolerance);
}

/// @brief 親の移動、親の付け替え、階層のアクティブ状態を反映する。
TEST_F(StaticMeshRenderReuseTest, ObservesParentMotionReparentingAndHierarchyActivation)
{
    auto& parent = m_scene.CreateGameObject("Parent");
    auto& child = Object(m_scene);
    child.SetParent(parent);
    child.transform.position = {2, 0, 0};
    scene::FlushWorldTransforms(m_scene);
    (void)Extract(1);
    parent.transform.position = {10, 0, 0};
    scene::FlushWorldTransforms(m_scene);
    const auto moved = Extract(2);
    EXPECT_EQ(Rebuilds(), 1u);
    EXPECT_VEC3_NEAR(moved.items[0].Geometry().boundsCenter, (math::Vector3{13, 0, 0}), testkit::kTolerance);
    parent.SetActive(false);
    EXPECT_TRUE(Extract(3).Objects().empty());
    parent.SetActive(true);
    ASSERT_TRUE(child.ClearParent());
    child.transform.position = {-3, 0, 0};
    scene::FlushWorldTransforms(m_scene);
    const auto detached = Extract(4);
    ASSERT_EQ(detached.items.size(), 1u);
    EXPECT_VEC3_NEAR(detached.items[0].Geometry().boundsCenter, (math::Vector3{-2, 0, 0}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(moved.items[0].Geometry().boundsCenter, (math::Vector3{13, 0, 0}), testkit::kTolerance);
}

/// @brief 先行レンダラーが離脱・復帰しても、入力が変わらない形状を保持する。
TEST_F(StaticMeshRenderReuseTest, KeepsUnchangedGeometryWhenAnEarlyRendererLeavesAndRejoins)
{
    auto& parent = m_scene.CreateGameObject("Parent");
    auto& child = Object(m_scene);
    child.SetParent(parent);
    for (int i = 0; i < 80; ++i) Object(m_scene);
    const auto full = Extract(1);
    ASSERT_EQ(full.Objects().size(), 81u);
    ASSERT_EQ(full.Objects().front().sourceIndex, child.GetID().index);

    parent.SetActive(false);
    const auto hidden = Extract(2);
    ASSERT_EQ(hidden.Objects().size(), 80u);
    EXPECT_EQ(hidden.Objects().front().sourceIndex, full.Objects()[1].sourceIndex);
    EXPECT_EQ(Rebuilds(), 0u);

    parent.SetActive(true);
    const auto visible = Extract(3);
    ASSERT_EQ(visible.Objects().size(), 81u);
    EXPECT_EQ(visible.Objects().front().sourceIndex, child.GetID().index);
    EXPECT_EQ(Rebuilds(), 0u);

    parent.SetActive(false);
    ASSERT_TRUE(child.ClearParent());
    child.transform.position.x = 5.0f;
    scene::FlushWorldTransforms(m_scene);
    const auto detached = Extract(4);
    ASSERT_EQ(detached.Objects().size(), 81u);
    EXPECT_EQ(detached.Objects().front().sourceIndex, child.GetID().index);
    EXPECT_FLOAT_EQ(detached.Objects().front().world.m[0][3], 5.0f);
    EXPECT_EQ(Rebuilds(), 1u);

    (void)Extract(5);
    EXPECT_EQ(Rebuilds(), 0u);
    EXPECT_EQ(SampleCount("RenderSceneExtractor::DenseGeometryFallback"), 0u);
}

/// @brief 上限付きキャッシュからの Scene 退役とレンダラー順の変更後に再検証する。
TEST_F(StaticMeshRenderReuseTest, RevalidatesAfterBoundedSceneEvictionAndRendererReordering)
{
    const auto firstId = Object(m_scene).GetID();
    auto& second = Object(m_scene);
    second.transform.worldPosition = {10, 0, 0};
    (void)Extract(1);
    std::array<std::unique_ptr<scene::Scene>, 5> others;
    for (auto& owner : others) {
        owner = std::make_unique<scene::Scene>();
        Object(*owner);
        (void)CollectSceneMeshInputs(*owner, 1);
    }
    (void)Extract(2);
    EXPECT_EQ(Rebuilds(), 0u);
    EXPECT_EQ(SampleCount("RenderSceneExtractor::ColdGeometry"), 1u);
    ASSERT_TRUE(m_scene.DestroyGameObject(firstId));
    auto& added = Object(m_scene);
    added.transform.worldPosition = {-2, 0, 0};
    const auto result = Extract(3);
    ASSERT_EQ(result.Objects().size(), 2u);
    scene::InvalidateCachedMeshInputs(m_scene, added.GetID());
    (void)Extract(4);
    EXPECT_EQ(Rebuilds(), 0u);
    scene::InvalidateCachedMeshInputs(m_scene, second.GetID());
    (void)Extract(5);
    EXPECT_EQ(Rebuilds(), 0u);
}

}
