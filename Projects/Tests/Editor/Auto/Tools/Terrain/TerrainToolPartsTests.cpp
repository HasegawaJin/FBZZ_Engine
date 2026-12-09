/// @file    TerrainToolPartsTests.cpp
/// @brief   TerrainTool から取り出した純粋な判断 (ブラシのキー調整・Ramp の標本数・草の層の解決・ストロークの行範囲・高さ場のレイ判定) の契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ImGui の描画を伴う操作は TerrainToolAuthoringTests が通しで検証する。ここは部品単独で数値を固定する。
/// @see Docs/design/terrain-layers.md
#include <TestKit/TestKit.hpp>

#include <Tools/TerrainGrassSection.hpp>
#include <Tools/TerrainHeightStampPaint.hpp>
#include <Tools/TerrainRaycast.hpp>
#include <Tools/TerrainScatter.hpp>
#include <Tools/TerrainSculptMode.hpp>
#include <Tools/TerrainStrokeRecorder.hpp>
#include <Tools/TerrainToolState.hpp>

#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::tests {

using editor::TerrainStrokeRecorder;
using editor::TerrainToolMode;
using editor::TerrainToolState;

/// @name ブラシのキー調整

/// @brief 半径は現在のモードの上限へ丸められる。
TEST(TerrainToolStateTest, ClampsTheRadiusToTheModeLimit)
{
    TerrainToolState state;
    state.brush.radius = 400.0f;
    state.StepBrushByKeys({.decrease = false, .increase = false, .shift = false});
    EXPECT_FLOAT_EQ(state.brush.radius, 50.0f);

    state.mode = TerrainToolMode::Paint;
    state.brush.radius = 4000.0f;
    state.StepBrushByKeys({.decrease = false, .increase = false, .shift = false});
    EXPECT_FLOAT_EQ(state.brush.radius, editor::TERRAIN_PAINT_MAX_BRUSH_RADIUS);
}

/// @brief [ / ] は半径の 1 割ずつ、Shift 併用では強度を 0.02 ずつ動かす。
TEST(TerrainToolStateTest, BracketKeysStepTheRadiusOrTheStrength)
{
    TerrainToolState state;
    state.brush.radius = 10.0f;
    state.StepBrushByKeys({.decrease = false, .increase = true, .shift = false});
    EXPECT_FLOAT_EQ(state.brush.radius, 11.0f);
    // 刻み幅はそのときの半径の 1 割なので、11 から縮めると 9.9 になる (元の 10 には戻らない)。
    state.StepBrushByKeys({.decrease = true, .increase = false, .shift = false});
    EXPECT_FLOAT_EQ(state.brush.radius, 9.9f);

    state.brush.strength = 0.5f;
    state.StepBrushByKeys({.decrease = false, .increase = true, .shift = true});
    EXPECT_FLOAT_EQ(state.brush.strength, 0.52f);
    EXPECT_FLOAT_EQ(state.brush.radius, 9.9f);
}

/// @brief 両方のキーが同じフレームで押されたときは、同じ刻み幅で戻って元の値になる。
TEST(TerrainToolStateTest, BothKeysInOneFrameShareTheSameStep)
{
    TerrainToolState state;
    state.brush.radius = 10.0f;
    state.StepBrushByKeys({.decrease = true, .increase = true, .shift = false});
    EXPECT_FLOAT_EQ(state.brush.radius, 10.0f);
}

/// @brief 半径と強度は下限・上限を越えない。
TEST(TerrainToolStateTest, StepsStopAtTheLowerAndUpperBounds)
{
    TerrainToolState state;
    state.brush.radius = 0.5f;
    state.StepBrushByKeys({.decrease = true, .increase = false, .shift = false});
    EXPECT_FLOAT_EQ(state.brush.radius, 0.5f);

    state.brush.strength = 0.99f;
    state.StepBrushByKeys({.decrease = false, .increase = true, .shift = true});
    EXPECT_FLOAT_EQ(state.brush.strength, 1.0f);
    state.brush.strength = 0.005f;
    state.StepBrushByKeys({.decrease = true, .increase = false, .shift = true});
    EXPECT_FLOAT_EQ(state.brush.strength, 0.001f);
}

/// @name Ramp の標本数

/// @brief 長さ 0 でも両端と中点の 3 点は取る。
TEST(TerrainSculptModeTest, RampSamplesAtLeastThreePoints)
{
    EXPECT_EQ(editor::TerrainSculptMode::RampSampleCount(0.0f, 5.0f), 3);
}

/// @brief 半径刻みで標本化し、長い坂でも 256 点で打ち切る。
TEST(TerrainSculptModeTest, RampSamplesAtRadiusSpacingAndCapsAt256)
{
    EXPECT_EQ(editor::TerrainSculptMode::RampSampleCount(100.0f, 5.0f), 22);
    EXPECT_EQ(editor::TerrainSculptMode::RampSampleCount(1.0e6f, 5.0f), 256);
}

/// @brief 半径 0.5 m 未満は 0.5 m として数える。
TEST(TerrainSculptModeTest, RampTreatsTinyRadiiAsHalfAMetre)
{
    EXPECT_EQ(editor::TerrainSculptMode::RampSampleCount(10.0f, 0.1f), 22);
}

/// @name 草の層の解決

/// @brief 草を育てるときは Fiber の層へ塗り、層の範囲外なら塗らない。
TEST(TerrainGrassSectionTest, GrowPaintsTheFiberLayerWhenItIsInRange)
{
    EXPECT_EQ(editor::TerrainGrassSection::ResolvePaintLayer(false, -1, 2, 4), 2);
    EXPECT_EQ(editor::TerrainGrassSection::ResolvePaintLayer(false, -1, 5, 4), -1);
}

/// @brief 草を消すときは選んだ別の層へ塗り替える。未選択や草の層自身では塗らない。
TEST(TerrainGrassSectionTest, ErasePaintsTheChosenOtherLayer)
{
    EXPECT_EQ(editor::TerrainGrassSection::ResolvePaintLayer(true, 1, 2, 4), 1);
    EXPECT_EQ(editor::TerrainGrassSection::ResolvePaintLayer(true, 2, 2, 4), -1);
    EXPECT_EQ(editor::TerrainGrassSection::ResolvePaintLayer(true, -1, 2, 4), -1);
    EXPECT_EQ(editor::TerrainGrassSection::ResolvePaintLayer(true, 9, 2, 4), -1);
}

/// @name 高さスタンプのキー調整

/// @brief [ は寸法を 0.9 倍、] は 1.1 倍にし、Shift 併用では強度を動かす。
TEST(TerrainHeightStampPaintTest, KeysScaleTheSizeOrMoveTheStrength)
{
    TerrainToolState state;
    editor::TerrainHeightStampPaint stamp(state);
    const float width = stamp.Settings().width;
    stamp.StepByKeys({.decrease = true, .increase = false, .shift = false});
    EXPECT_FLOAT_EQ(stamp.Settings().width, width * 0.9f);
    EXPECT_FLOAT_EQ(stamp.Settings().depth, stamp.Settings().width);

    const float strength = stamp.Settings().strength;
    stamp.StepByKeys({.decrease = true, .increase = false, .shift = true});
    EXPECT_NEAR(stamp.Settings().strength, strength - 0.02f, 1.0e-6f);
}

/// @name ストロークの行範囲

/// @brief 斜めに触れた範囲は行ごとに記録し、囲み矩形の空白は含めない。
TEST(TerrainStrokeRecorderTest, RecordsEachRowSeparately)
{
    TerrainStrokeRecorder::Snapshot snapshot;
    snapshot.Include({0, 0, 2, 1}, TerrainStrokeRecorder::Channel::HEIGHT);
    snapshot.Include({8, 4, 9, 4}, TerrainStrokeRecorder::Channel::HEIGHT);

    const auto& rows = snapshot.rows[static_cast<std::size_t>(TerrainStrokeRecorder::Channel::HEIGHT)];
    ASSERT_EQ(rows.size(), 5u);
    EXPECT_EQ(rows[0].minX, 0);
    EXPECT_EQ(rows[0].maxX, 2);
    EXPECT_EQ(rows[1].maxX, 2);
    EXPECT_GT(rows[2].minX, rows[2].maxX);
    EXPECT_EQ(rows[4].minX, 8);
    EXPECT_EQ(rows[4].maxX, 9);
    EXPECT_EQ(snapshot.edited.minX, 0);
    EXPECT_EQ(snapshot.edited.maxX, 9);
    EXPECT_EQ(snapshot.edited.maxZ, 4);
}

/// @brief 同じ行へ重ねて触れると範囲を広げ、他のチャンネルの範囲は動かさない。
TEST(TerrainStrokeRecorderTest, MergesRowsInTheSameChannelOnly)
{
    TerrainStrokeRecorder::Snapshot snapshot;
    snapshot.Include({2, 0, 3, 0}, TerrainStrokeRecorder::Channel::SPLAT);
    snapshot.Include({5, 0, 6, 0}, TerrainStrokeRecorder::Channel::SPLAT);

    const auto& splat = snapshot.rows[static_cast<std::size_t>(TerrainStrokeRecorder::Channel::SPLAT)];
    ASSERT_EQ(splat.size(), 1u);
    EXPECT_EQ(splat[0].minX, 2);
    EXPECT_EQ(splat[0].maxX, 6);
    EXPECT_TRUE(snapshot.rows[static_cast<std::size_t>(TerrainStrokeRecorder::Channel::HEIGHT)].empty());
    EXPECT_TRUE(snapshot.heightRegion.Empty());
    EXPECT_FALSE(snapshot.splatRegion.Empty());
}

/// @brief 空の矩形は何も記録しない。
TEST(TerrainStrokeRecorderTest, IgnoresEmptyRegions)
{
    TerrainStrokeRecorder::Snapshot snapshot;
    snapshot.Include({}, TerrainStrokeRecorder::Channel::HOLES);
    EXPECT_TRUE(snapshot.edited.Empty());
    EXPECT_TRUE(snapshot.rows[static_cast<std::size_t>(TerrainStrokeRecorder::Channel::HOLES)].empty());
}

/// @brief シーンの世代が変わるとストロークは終了し、同じ世代では何もしない。
TEST(TerrainStrokeRecorderTest, SceneGenerationChangeEndsTheStroke)
{
    TerrainStrokeRecorder recorder;
    EXPECT_FALSE(recorder.SyncSceneGeneration(0));
    recorder.BeginIfIdle();
    EXPECT_TRUE(recorder.IsActive());
    recorder.AdvanceStep();
    EXPECT_EQ(recorder.Step(), 1u);
    EXPECT_FALSE(recorder.SyncSceneGeneration(0));
    EXPECT_TRUE(recorder.IsActive());
    EXPECT_TRUE(recorder.SyncSceneGeneration(7));
    EXPECT_FALSE(recorder.IsActive());
}

/// @name 高さ場のレイ判定

namespace {

scene::TerrainComponent MakeFlatTerrain()
{
    scene::TerrainComponent terrain;
    terrain.Resize(5, 5);
    terrain.cellSize = 4.0f;
    terrain.maxHeight = 100.0f;
    return terrain;
}

} // namespace

/// @brief 真上からのレイは、その XZ の地表で当たる。
TEST(TerrainRaycastTest, VerticalRayHitsTheSurface)
{
    const auto terrain = MakeFlatTerrain();
    const scene::Transform transform;
    math::Vector3 hit;
    ASSERT_TRUE(editor::RaycastTerrainHeightfield(math::Ray{{6.0f, 50.0f, 6.0f}, {0.0f, -1.0f, 0.0f}}, terrain, transform, hit));
    EXPECT_NEAR(hit.x, 6.0f, 1.0e-4f);
    EXPECT_NEAR(hit.y, 0.0f, 1.0e-4f);
    EXPECT_NEAR(hit.z, 6.0f, 1.0e-4f);
}

/// @brief 斜めのレイは格子を辿って地表の交点を返す。
TEST(TerrainRaycastTest, SlantedRayHitsWhereItReachesTheGround)
{
    const auto terrain = MakeFlatTerrain();
    const scene::Transform transform;
    math::Vector3 hit;
    ASSERT_TRUE(editor::RaycastTerrainHeightfield(
        math::Ray{{1.0f, 8.0f, 1.0f}, math::Vector3{1.0f, -1.0f, 1.0f}.Normalized()}, terrain, transform, hit));
    EXPECT_NEAR(hit.x, 9.0f, 1.0e-3f);
    EXPECT_NEAR(hit.y, 0.0f, 1.0e-3f);
    EXPECT_NEAR(hit.z, 9.0f, 1.0e-3f);
}

/// @brief 地形の外へ向かうレイと、上へ向かうレイは当たらない。
TEST(TerrainRaycastTest, MissesOutsideOrUpward)
{
    const auto terrain = MakeFlatTerrain();
    const scene::Transform transform;
    math::Vector3 hit;
    EXPECT_FALSE(editor::RaycastTerrainHeightfield(math::Ray{{100.0f, 50.0f, 100.0f}, {0.0f, -1.0f, 0.0f}}, terrain, transform, hit));
    EXPECT_FALSE(editor::RaycastTerrainHeightfield(
        math::Ray{{6.0f, 5.0f, 6.0f}, math::Vector3{0.0f, 1.0f, 0.1f}.Normalized()}, terrain, transform, hit));
}

/// @brief 穴のセルは交差しない。
TEST(TerrainRaycastTest, SkipsHoleCells)
{
    auto terrain = MakeFlatTerrain();
    terrain.holeData.assign(terrain.CellCount(), 1);
    const scene::Transform transform;
    math::Vector3 hit;
    EXPECT_FALSE(editor::RaycastTerrainHeightfield(math::Ray{{6.0f, 50.0f, 6.0f}, {0.0f, -1.0f, 0.0f}}, terrain, transform, hit));
}

} // namespace fbzz::tests
