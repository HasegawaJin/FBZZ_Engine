/// @file    RenderSettingsTests.cpp
/// @brief   Game View 用に診断表示を外した設定が、診断表示だけを落とすことを検証する (Graphics 側の RenderSettings と Engine 側の DebugViewSettings)。
/// @author  Hasegawa Jin
/// @date    2026-09-11
///
/// @note Scene View の診断表示を Game View へ漏らさず、画質設定は保持する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <initializer_list>
#include <limits>
#include <utility>

namespace fbzz::tests {

using renderer::RenderSettings;
using scene::DebugViewSettings;
using renderer::RenderingPipeline;
using renderer::ViewMode;

class RenderSettingsTest : public testkit::EngineFixture {};

namespace {

RenderSettings MakeEveryDiagnosticOn()
{
    RenderSettings settings;
    settings.plan.viewMode                      = ViewMode::WireframeUnlit;
    settings.particles.overdrawView          = true;
    settings.particles.overdrawReadback      = true;
    settings.shadow.debugVisualizeCascades = true;
    settings.clustered.debugHeatmap        = true;
    return settings;
}

DebugViewSettings MakeEveryDebugViewOn()
{
    DebugViewSettings view;
    view.showColliders        = true;
    view.showWheelColliders   = true;
    view.showTerrainCollision = true;
    view.showDecalBounds      = true;
    view.showNavMesh          = true;
    view.showNavSensors       = true;
    view.showSkeleton         = true;
    view.showGrid             = true;
    view.showLightRange       = true;
    view.showVFXGizmos        = true;
    view.showFlowFields       = true;
    view.showFlowSamples      = true;
    view.showPhysicsVolumes   = true;
    view.showContacts         = true;
    view.showWaterFlow        = true;
    view.showConstraints      = true;
    view.showRagdoll          = true;
    view.showScriptGizmos     = true;
    view.showRigidBodies      = true;
    view.showIK               = true;
    view.showSpringBones      = true;
    view.showAttachments      = true;
    view.showVFXPaths         = true;
    view.showTerrainBounds    = true;
    view.showLODBounds        = true;
    view.showUIRects          = true;
    return view;
}

} /// @note namespace

/// @brief Checks strip debug visualization turns off every diagnostic view Graphics reads.
TEST_F(RenderSettingsTest, StripDebugVisualizationTurnsOffEveryDiagnosticView)
{
    RenderSettings settings = MakeEveryDiagnosticOn();
    settings.StripDebugVisualization();

    EXPECT_TRUE(settings.plan.viewMode == ViewMode::Lit);
    EXPECT_FALSE(settings.particles.overdrawView);
    EXPECT_FALSE(settings.particles.overdrawReadback);
    EXPECT_FALSE(settings.shadow.debugVisualizeCascades);
    EXPECT_FALSE(settings.clustered.debugHeatmap);
}

/// @brief Checks the Engine-side debug view strip turns off every overlay switch.
TEST_F(RenderSettingsTest, DebugViewStripForGameViewTurnsOffEverySwitch)
{
    DebugViewSettings view = MakeEveryDebugViewOn();
    view.StripForGameView();

    EXPECT_FALSE(view.showColliders);
    EXPECT_FALSE(view.showWheelColliders);
    EXPECT_FALSE(view.showTerrainCollision);
    EXPECT_FALSE(view.showDecalBounds);
    EXPECT_FALSE(view.showNavMesh);
    EXPECT_FALSE(view.showNavSensors);
    EXPECT_FALSE(view.showSkeleton);
    EXPECT_FALSE(view.showGrid);
    EXPECT_FALSE(view.showLightRange);
    EXPECT_FALSE(view.showVFXGizmos);
    EXPECT_FALSE(view.showFlowFields);
    EXPECT_FALSE(view.showFlowSamples);
    EXPECT_FALSE(view.showPhysicsVolumes);
    EXPECT_FALSE(view.showContacts);
    EXPECT_FALSE(view.showWaterFlow);
    EXPECT_FALSE(view.showConstraints);
    EXPECT_FALSE(view.showRagdoll);
    EXPECT_FALSE(view.showScriptGizmos);
    EXPECT_FALSE(view.showRigidBodies);
    EXPECT_FALSE(view.showIK);
    EXPECT_FALSE(view.showSpringBones);
    EXPECT_FALSE(view.showAttachments);
    EXPECT_FALSE(view.showVFXPaths);
    EXPECT_FALSE(view.showTerrainBounds);
    EXPECT_FALSE(view.showLODBounds);
}

/// @brief Play 中の Scene View にも車輪の表示切り替えを伝える。
TEST_F(RenderSettingsTest, DebugViewCopyFollowsWheelColliderOverlay)
{
    DebugViewSettings sceneView;
    DebugViewSettings playView;
    EXPECT_FALSE(sceneView.showWheelColliders);

    sceneView.showWheelColliders = true;
    playView = sceneView;
    EXPECT_TRUE(playView.showWheelColliders);

    sceneView.showWheelColliders = false;
    playView = sceneView;
    EXPECT_FALSE(playView.showWheelColliders);
}

/// @brief Debug view copy carries every switch and the draw modes.
TEST_F(RenderSettingsTest, DebugViewCopyCarriesEverySwitchAndMode)
{
    DebugViewSettings source = MakeEveryDebugViewOn();
    source.navMeshDrawMode     = scene::NavMeshDrawMode::Voxels;
    source.navMeshDrawDistance = 33.0f;
    source.skeletonSelectedOnly = false;
    source.colliderFilter.meshes = false;

    DebugViewSettings destination;
    destination = source;

    EXPECT_TRUE(destination.showColliders);
    EXPECT_TRUE(destination.showUIRects);
    EXPECT_TRUE(destination.showLODBounds);
    EXPECT_TRUE(destination.navMeshDrawMode == scene::NavMeshDrawMode::Voxels);
    EXPECT_FLOAT_EQ(destination.navMeshDrawDistance, 33.0f);
    EXPECT_FALSE(destination.skeletonSelectedOnly);
    EXPECT_FALSE(destination.colliderFilter.meshes);
}

/// @brief The collider filter is a drawing mode, so stripping for the Game View keeps it.
TEST_F(RenderSettingsTest, DebugViewStripKeepsTheColliderFilter)
{
    DebugViewSettings view = MakeEveryDebugViewOn();
    view.colliderFilter.sleepingBodies = false;
    const scene::ColliderDebugFilter before = view.colliderFilter;

    view.StripForGameView();

    EXPECT_TRUE(view.colliderFilter == before);
}

/// @brief Each collider state is switched by its own filter and has its own color.
TEST_F(RenderSettingsTest, ColliderFilterSwitchesEachStateSeparately)
{
    using scene::ColliderDebugFilter;
    using scene::ColliderDebugState;
    const std::initializer_list<std::pair<ColliderDebugState, bool ColliderDebugFilter::*>> states = {
        {ColliderDebugState::TRIGGER, &ColliderDebugFilter::triggers},
        {ColliderDebugState::CHARACTER, &ColliderDebugFilter::characters},
        {ColliderDebugState::STATIC, &ColliderDebugFilter::staticBodies},
        {ColliderDebugState::SLEEPING, &ColliderDebugFilter::sleepingBodies},
        {ColliderDebugState::MOVING, &ColliderDebugFilter::movingBodies},
    };
    for (const auto& [hidden, member] : states) {
        ColliderDebugFilter filter;
        filter.*member = false;
        for (const auto& [state, unused] : states) {
            (void)unused;
            EXPECT_EQ(filter.Shows(state), state != hidden);
            const math::Vector4 difference = scene::ColliderDebugColor(state) - scene::ColliderDebugColor(hidden);
            EXPECT_EQ(difference.x == 0.0f && difference.y == 0.0f && difference.z == 0.0f, state == hidden);
        }
    }
}

/// @brief Debug view strip keeps UI rects.
TEST_F(RenderSettingsTest, DebugViewStripKeepsUIRects)
{
    // UI の当たり判定を試すクリックは Game View で行う。ここで消すと矩形を見ながら押せない。
    DebugViewSettings view = MakeEveryDebugViewOn();
    view.StripForGameView();

    EXPECT_TRUE(view.showUIRects);
}

/// @brief Script gizmos are off by default.
TEST_F(RenderSettingsTest, ScriptGizmosAreOffByDefault)
{
    // 配布ビルドは Strip を通さず既定値で描くので、既定が true だとゲーム画面にギズモが乗る。
    const DebugViewSettings view;
    EXPECT_FALSE(view.showScriptGizmos);
}

/// @brief Debug view defaults match the previous RenderSettings defaults.
TEST_F(RenderSettingsTest, DebugViewDefaultsMatchPreviousRenderSettingsDefaults)
{
    // 診断表示の置き場を移しただけなので、何も渡さないビューは従来と同じ絵になる。
    const DebugViewSettings view;
    EXPECT_TRUE(view.showNavMesh);
    EXPECT_TRUE(view.skeletonSelectedOnly);
    EXPECT_TRUE(view.navMeshDrawMode == scene::NavMeshDrawMode::Solid);
    EXPECT_FLOAT_EQ(view.navMeshDrawDistance, 120.0f);
    EXPECT_FALSE(view.showColliders);
    EXPECT_FALSE(view.showWheelColliders);
    EXPECT_FALSE(view.showTerrainCollision);
    EXPECT_FALSE(view.showDecalBounds);
    EXPECT_FALSE(view.showNavSensors);
    EXPECT_FALSE(view.showSkeleton);
    EXPECT_FALSE(view.showGrid);
    EXPECT_FALSE(view.showLightRange);
    EXPECT_FALSE(view.showVFXGizmos);
    EXPECT_FALSE(view.showFlowFields);
    EXPECT_FALSE(view.showFlowSamples);
    EXPECT_FALSE(view.showPhysicsVolumes);
    EXPECT_FALSE(view.showContacts);
    EXPECT_FALSE(view.showWaterFlow);
    EXPECT_FALSE(view.showConstraints);
    EXPECT_FALSE(view.showRagdoll);
    EXPECT_FALSE(view.showRigidBodies);
    EXPECT_FALSE(view.showIK);
    EXPECT_FALSE(view.showSpringBones);
    EXPECT_FALSE(view.showAttachments);
    EXPECT_FALSE(view.showVFXPaths);
    EXPECT_FALSE(view.showTerrainBounds);
    EXPECT_FALSE(view.showLODBounds);
    EXPECT_FALSE(view.showUIRects);
}

/// @brief Debug view strip keeps skeleton filter mode and NavMesh draw mode.
TEST_F(RenderSettingsTest, DebugViewStripKeepsDrawModes)
{
    // «選択中だけ» や NavMesh の描き方は表示ではなくモード。Scene View へ戻ったときに選び直させない。
    DebugViewSettings view = MakeEveryDebugViewOn();
    view.skeletonSelectedOnly = false;
    view.navMeshDrawMode      = scene::NavMeshDrawMode::Portals;
    view.navMeshDrawDistance  = 45.0f;
    view.StripForGameView();

    EXPECT_FALSE(view.skeletonSelectedOnly);
    EXPECT_TRUE(view.navMeshDrawMode == scene::NavMeshDrawMode::Portals);
    EXPECT_FLOAT_EQ(view.navMeshDrawDistance, 45.0f);
}

/// @brief Is selected matches index and generation.
TEST_F(RenderSettingsTest, IsSelectedMatchesIndexAndGeneration)
{
    RenderSettings settings;
    settings.selection.selectedObjects.push_back({ 7u, 3u });

    EXPECT_TRUE(settings.selection.IsSelected(7u, 3u));
    EXPECT_FALSE(settings.selection.IsSelected(7u, 4u));
    EXPECT_FALSE(settings.selection.IsSelected(8u, 3u));
}

/// @brief Strip debug visualization keeps look settings.
TEST_F(RenderSettingsTest, StripDebugVisualizationKeepsLookSettings)
{
    RenderSettings settings;
    settings.plan.pipeline       = RenderingPipeline::DeferredPlus;
    settings.shadow.enabled  = false;
    settings.display.renderScale    = 0.7f;
    settings.display.brightness = 1.5f;
    settings.particles.budget = 1234;
    settings.clustered.maxDistance = 90.0f;
    settings.StripDebugVisualization();

    EXPECT_TRUE(settings.plan.pipeline == RenderingPipeline::DeferredPlus);
    EXPECT_FALSE(settings.shadow.enabled);
    EXPECT_FLOAT_EQ(settings.display.renderScale, 0.7f);
    EXPECT_FLOAT_EQ(settings.display.brightness, 1.5f);
    EXPECT_EQ(settings.particles.budget, 1234);
    EXPECT_FLOAT_EQ(settings.clustered.maxDistance, 90.0f);
}

/// @brief Hybrid workload presets are valid and leave other settings alone.
TEST_F(RenderSettingsTest, HybridWorkloadPresetsAreValidAndLeaveOtherSettingsAlone)
{
    RenderSettings settings;
    settings.modeRequest.mode = renderer::RenderMode::RASTER;
    settings.display.renderScale = 0.75f;
    settings.ssr.enabled = false;
    for (auto preset : {renderer::HybridQualityPreset::LOW, renderer::HybridQualityPreset::BALANCED,
        renderer::HybridQualityPreset::HIGH, renderer::HybridQualityPreset::PERFORMANCE}) {
        settings.hybridQuality = renderer::MakeHybridQualityPreset(preset);
        EXPECT_TRUE(renderer::IsHybridQualityValid(settings.hybridQuality));
        EXPECT_EQ(renderer::DetectHybridQualityPreset(settings.hybridQuality), preset);
        settings.StripDebugVisualization();
        EXPECT_EQ(renderer::DetectHybridQualityPreset(settings.hybridQuality), preset);
        EXPECT_EQ(settings.modeRequest.mode, renderer::RenderMode::RASTER);
        EXPECT_FALSE(settings.ssr.enabled);
        EXPECT_FLOAT_EQ(settings.display.renderScale, 0.75f);
    }
    settings.hybridQuality.reflectionSamples = 3;
    EXPECT_EQ(renderer::DetectHybridQualityPreset(settings.hybridQuality), renderer::HybridQualityPreset::CUSTOM);
}

/// @brief Hybrid workload rejects unsafe counts and non-finite targets.
TEST_F(RenderSettingsTest, HybridWorkloadRejectsUnsafeCountsAndNonFiniteTargets)
{
    renderer::HybridQualitySettings quality;
    EXPECT_TRUE(renderer::IsHybridQualityValid(quality));
    quality.reflectionSamples = 0;
    EXPECT_FALSE(renderer::IsHybridQualityValid(quality));
    quality.reflectionSamples = 65;
    EXPECT_FALSE(renderer::IsHybridQualityValid(quality));
    quality = {};
    quality.maxTraceDistance = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(renderer::IsHybridQualityValid(quality));
    quality = {};
    quality.frameBudgetMs = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(renderer::IsHybridQualityValid(quality));
    quality = {};
    quality.maxHistoryMiB = 0;
    EXPECT_FALSE(renderer::IsHybridQualityValid(quality));
}

/// @brief Performance quality limits transport and keeps legacy defaults.
TEST_F(RenderSettingsTest, PerformanceQualityLimitsTransportAndKeepsLegacyDefaults)
{
    const renderer::HybridQualitySettings legacy;
    EXPECT_EQ(legacy.reflectionResolutionDivisor, 1u);
    EXPECT_FALSE(legacy.glassStochastic);
    const auto quality = renderer::MakeHybridQualityPreset(renderer::HybridQualityPreset::PERFORMANCE);
    EXPECT_EQ(quality.reflectionSamples, 1u);
    EXPECT_EQ(quality.reflectionResolutionDivisor, 2u);
    EXPECT_TRUE(quality.glassStochastic);
    EXPECT_EQ(quality.glassBoundaryLimit, legacy.glassBoundaryLimit);
    EXPECT_FLOAT_EQ(quality.frameBudgetMs, 1000.0f / 120.0f);
    EXPECT_TRUE(renderer::IsHybridQualityValid(quality));
    for (uint32_t divisor : {0u, 3u, 4u}) {
        auto invalid = quality;
        invalid.reflectionResolutionDivisor = divisor;
        EXPECT_FALSE(renderer::IsHybridQualityValid(invalid));
    }
}

} /// @note namespace fbzz::tests
