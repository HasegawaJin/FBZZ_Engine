/// @file    ProfilerFrameSummaryTests.cpp
/// @brief   計測区間の分類、メインスレッドの内訳、遅れの原因の判定、重いフレームの抽出の契約。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <Profiler/AnalysisProfilerCpu.hpp>
#include <Profiler/ProfilerCategories.hpp>
#include <Profiler/ProfilerFrameSummary.hpp>
#include <Profiler/ProfilerGroups.hpp>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {

using editor::detail::FrameBottleneck;
using editor::detail::ProfilerCategoryId;

constexpr double BUDGET_MS = 1000.0 / 60.0; ///< 60 fps の目標フレーム時間 [ms]。

profiler::ProfileSample Sample(uint64_t id, uint64_t parent, uint64_t key, double inclusiveMs, double selfMs)
{
    profiler::ProfileSample sample;
    sample.sampleId = id;
    sample.parentSampleId = parent;
    sample.sampleKey = key;
    sample.inclusiveMs = inclusiveMs;
    sample.selfMs = selfMs;
    sample.selfAvailable = true;
    sample.startAvailable = true;
    sample.depth = parent == 0 ? 0 : 1;
    sample.sampleKind = profiler::ProfileSampleKind::TIMED_SCOPE;
    sample.status = profiler::ProfileSampleStatus::COMPLETE;
    return sample;
}

profiler::ProfileSample External(uint64_t id, uint64_t parent, uint64_t key, double elapsedMs)
{
    auto sample = Sample(id, parent, key, elapsedMs, 0.0);
    sample.selfAvailable = false;
    sample.startAvailable = false;
    sample.sampleKind = profiler::ProfileSampleKind::EXTERNAL_DURATION;
    return sample;
}

editor::detail::ProfilerCategory Classify(const profiler::ProfileRecord& record)
{
    return editor::detail::ClassifyProfilerScope(record.name, record.category);
}

editor::detail::ProfilerFrameTimes Times(double intervalMs, double cpuMs, double waitMs, std::optional<double> gpuMs)
{
    return {intervalMs, cpuMs, waitMs, gpuMs, BUDGET_MS};
}

} /// @note namespace

class ProfilerFrameSummaryTest : public testkit::Fixture {
protected:
    profiler::PerformanceSnapshot m_snapshot; ///< 組み立て中の 1 フレームの計測結果。

    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_snapshot.available = true;
        m_snapshot.complete = true;
    }

    void Describe(uint64_t key, std::string name)
    {
        profiler::PerformanceDescriptor descriptor;
        descriptor.sampleKey = key;
        descriptor.name = std::move(name);
        descriptor.category = "General";
        m_snapshot.descriptors.push_back(std::move(descriptor));
    }
};

/// @brief Scopes are classified by owner, not by a word inside the name.
TEST_F(ProfilerFrameSummaryTest, ScopesAreClassifiedByOwnerNotByAWordInsideTheName)
{
    const std::pair<const char*, ProfilerCategoryId> expected[] = {
        {"ThreadedRenderer::PacketCompletionWait", ProfilerCategoryId::WAITING},
        {"ThreadedRenderer::SubmitPacket", ProfilerCategoryId::RENDERING},
        {"DX12Frame::WaitForFence", ProfilerCategoryId::WAITING},
        {"Scheduler main wait", ProfilerCategoryId::WAITING},
        {"TerrainTool::ApplyDab", ProfilerCategoryId::EDITOR},
        {"TerrainStrip::Bind", ProfilerCategoryId::RENDERING},
        {"AnimationGraphPanel::Canvas", ProfilerCategoryId::EDITOR},
        {"EditorApp::RenderSceneView", ProfilerCategoryId::RENDERING},
        {"RagdollRig::Step", ProfilerCategoryId::PHYSICS},
        {"physics::World::Step", ProfilerCategoryId::PHYSICS},
        {"TransformSystem.PostPhysics", ProfilerCategoryId::SCENE},
        {"LateScriptSystem::Dispatch", ProfilerCategoryId::SCRIPTS},
        {"UnregisteredOwner::Render", ProfilerCategoryId::OTHERS},
    };
    for (const auto& [name, category] : expected) {
        SCOPED_TRACE(name);
        EXPECT_EQ(editor::detail::ClassifyProfilerScope(name, "General").id, category);
    }
    EXPECT_EQ(editor::detail::ClassifyProfilerScope("GBuffer", "Rendering").id, ProfilerCategoryId::RENDERING);
    EXPECT_EQ(editor::detail::ClassifyProfilerScope("Scene", "Editor Panels").id, ProfilerCategoryId::EDITOR);
}

/// @brief Groups never leave the category they divide.
TEST_F(ProfilerFrameSummaryTest, GroupsStayInsideTheirCategory)
{
    using editor::detail::ProfilerGroupId;
    const std::pair<const char*, std::optional<ProfilerGroupId>> expected[] = {
        {"RenderSceneExtractor::Geometry", ProfilerGroupId::RENDER_PREPARE},
        {"RenderSystem::DirectionalShadowCache", ProfilerGroupId::RENDER_SHADOWS},
        {"ThreadedRenderer::SubmitPacket", ProfilerGroupId::RENDER_SUBMIT},
        {"ThreadedRenderer::PacketCompletionWait", ProfilerGroupId::WAIT_GPU},
        {"physics::World::Step", ProfilerGroupId::PHYSICS_STEP},
        {"PhysicsSystem::SyncColliders", ProfilerGroupId::PHYSICS_SYNC},
        {"LateScriptSystem::Dispatch", ProfilerGroupId::SCRIPT_LATE},
        {"LateScriptSystem::NativePoseTransfer", ProfilerGroupId::SCRIPT_TRANSFER},
        {"Inspector::Physics", ProfilerGroupId::EDITOR_INSPECTOR},
        {"AudioSystem", std::nullopt},
        {"UnregisteredOwner::Render", std::nullopt},
    };
    for (const auto& [name, group] : expected) {
        SCOPED_TRACE(name);
        const auto category = editor::detail::ClassifyProfilerScope(name, "General").id;
        EXPECT_EQ(editor::detail::ClassifyProfilerGroup(name, category), group);
        if (group) {
            EXPECT_EQ(editor::detail::ProfilerGroups()[static_cast<size_t>(*group)].category, category);
        }
    }
    // 画面名で記録されるパネルは、同じ名前のシステムがあってもエディターの区分に入る。
    EXPECT_EQ(editor::detail::ClassifyProfilerGroup("Scene", ProfilerCategoryId::EDITOR), ProfilerGroupId::EDITOR_PANELS);
}

/// @brief Render passes fall into the same stage on the CPU and the GPU.
TEST_F(ProfilerFrameSummaryTest, RenderPassesFallIntoTheSameStageOnTheCpuAndTheGpu)
{
    using editor::detail::ProfilerGroupId;
    const std::pair<const char*, ProfilerGroupId> expected[] = {
        {"Shadow", ProfilerGroupId::RENDER_SHADOWS},
        {"DeferredGBuffer", ProfilerGroupId::RENDER_OPAQUE},
        {"DeferredLighting", ProfilerGroupId::RENDER_LIGHTING},
        {"WaterInterface", ProfilerGroupId::RENDER_TRANSPARENT},
        {"Bloom", ProfilerGroupId::RENDER_POST},
        {"DebugColliders", ProfilerGroupId::RENDER_OVERLAY},
        {"CustomPostProcess3", ProfilerGroupId::RENDER_POST},
        {"BuildRayBLAS12", ProfilerGroupId::RENDER_RAY_TRACING},
    };
    for (const auto& [name, group] : expected) {
        SCOPED_TRACE(name);
        EXPECT_EQ(editor::detail::ClassifyRenderPass(name), group);
        const auto category = editor::detail::ClassifyProfilerScope(name, "Rendering").id;
        EXPECT_EQ(category, ProfilerCategoryId::RENDERING);
        EXPECT_EQ(editor::detail::ClassifyProfilerGroup(name, category), group);
    }
    EXPECT_FALSE(editor::detail::ClassifyRenderPass("UnknownPass").has_value());
}

/// @brief Group times add up to the time of their category.
TEST_F(ProfilerFrameSummaryTest, GroupTimesAddUpToTheTimeOfTheirCategory)
{
    using editor::detail::ProfilerGroupId;
    Describe(1, "PhysicsSystem");
    Describe(2, "physics::World::Step");
    Describe(3, "RagdollRig::Step");
    Describe(4, "Scheduler main wait");
    Describe(5, "DX12Frame::WaitForFence");
    m_snapshot.samples = {Sample(1, 0, 1, 8.0, 1.0), Sample(2, 1, 2, 5.0, 5.0), Sample(3, 1, 3, 2.0, 2.0),
        External(4, 0, 4, 1.5), Sample(5, 0, 5, 3.0, 3.0)};
    const auto tree = editor::detail::BuildRecordedProfTree(m_snapshot, Classify);
    const auto whole = editor::detail::BreakDownMainThread(tree, 15.0);

    const auto physics = editor::detail::BreakDownGroups(tree, ProfilerCategoryId::PHYSICS);
    EXPECT_DOUBLE_EQ(physics.Of(ProfilerGroupId::PHYSICS_STEP), 5.0);
    EXPECT_DOUBLE_EQ(physics.Of(ProfilerGroupId::PHYSICS_SYNC), 1.0);
    EXPECT_DOUBLE_EQ(physics.Of(ProfilerGroupId::PHYSICS_RAGDOLL), 2.0);
    EXPECT_DOUBLE_EQ(physics.Of(ProfilerGroupId::WAIT_GPU), 0.0);

    const auto waiting = editor::detail::BreakDownGroups(tree, ProfilerCategoryId::WAITING);
    EXPECT_DOUBLE_EQ(waiting.Of(ProfilerGroupId::WAIT_WORKERS), 1.5);
    EXPECT_DOUBLE_EQ(waiting.Of(ProfilerGroupId::WAIT_GPU), 3.0);

    for (const auto id : {ProfilerCategoryId::PHYSICS, ProfilerCategoryId::WAITING}) {
        const auto groups = editor::detail::BreakDownGroups(tree, id);
        double sum = groups.otherMs;
        for (const double ms : groups.groupMs) {
            sum += ms;
        }
        EXPECT_DOUBLE_EQ(sum, whole.Of(id));
    }
}

/// @brief Breakdown counts self time once and keeps parallel systems out of the main thread.
TEST_F(ProfilerFrameSummaryTest, BreakdownCountsSelfTimeOnceAndKeepsParallelSystemsOutOfTheMainThread)
{
    Describe(1, "PhysicsSystem");
    Describe(2, "physics::World::Step");
    Describe(3, "ThreadedRenderer::PacketCompletionWait");
    Describe(4, "ParticleSimulationSystem");
    Describe(5, "Scheduler queue wait");
    Describe(6, "Scheduler main wait");
    m_snapshot.samples = {Sample(1, 0, 1, 8.0, 2.0), Sample(2, 1, 2, 6.0, 6.0), Sample(3, 0, 3, 4.0, 4.0),
        External(4, 0, 4, 9.0), External(5, 0, 5, 50.0), External(6, 0, 6, 1.0)};
    const auto tree = editor::detail::BuildRecordedProfTree(m_snapshot, Classify);

    const auto breakdown = editor::detail::BreakDownMainThread(tree, 15.0);

    ASSERT_TRUE(breakdown.available);
    EXPECT_DOUBLE_EQ(breakdown.Of(ProfilerCategoryId::PHYSICS), 8.0);
    EXPECT_DOUBLE_EQ(breakdown.Of(ProfilerCategoryId::WAITING), 5.0);
    EXPECT_DOUBLE_EQ(breakdown.Of(ProfilerCategoryId::EFFECTS), 0.0);
    EXPECT_DOUBLE_EQ(breakdown.workerMs, 9.0);
    EXPECT_DOUBLE_EQ(breakdown.unattributedMs, 2.0);
    EXPECT_DOUBLE_EQ(breakdown.WorkMs(), 10.0);
}

/// @brief Every sample can be traced back to its tree node.
TEST_F(ProfilerFrameSummaryTest, EverySampleCanBeTracedBackToItsTreeNode)
{
    Describe(1, "ScriptSystem");
    Describe(2, "ScriptSystem::UpdateDispatch");
    m_snapshot.samples = {Sample(1, 0, 1, 3.0, 1.0), Sample(2, 1, 2, 1.0, 1.0), Sample(3, 1, 2, 1.0, 1.0), Sample(4, 1, 99, 1.0, 1.0)};

    const auto tree = editor::detail::BuildRecordedProfTree(m_snapshot, Classify);

    ASSERT_EQ(tree.sampleNodes.size(), 4u);
    EXPECT_EQ(tree.sampleNodes[1], tree.sampleNodes[2]);
    EXPECT_NE(tree.sampleNodes[0], tree.sampleNodes[1]);
    EXPECT_STREQ(tree.nodes[static_cast<size_t>(tree.sampleNodes[1])].name, "ScriptSystem::UpdateDispatch");
    EXPECT_EQ(tree.sampleNodes[3], -1);
}

/// @brief Judges the cause from work time so that waiting for a slow GPU is not blamed on the CPU.
TEST_F(ProfilerFrameSummaryTest, JudgesTheCauseFromWorkTimeSoThatWaitingForASlowGpuIsNotBlamedOnTheCpu)
{
    using editor::detail::JudgeFrame;
    EXPECT_EQ(JudgeFrame(Times(16.7, 15.0, 3.0, 9.0)), FrameBottleneck::WITHIN_BUDGET);
    EXPECT_EQ(JudgeFrame(Times(28.0, 27.0, 18.0, 26.0)), FrameBottleneck::GPU);
    EXPECT_EQ(JudgeFrame(Times(28.0, 27.0, 4.0, 9.0)), FrameBottleneck::CPU);
    EXPECT_EQ(JudgeFrame(Times(40.0, 39.0, 2.0, 30.0)), FrameBottleneck::CPU_AND_GPU);
    EXPECT_EQ(JudgeFrame(Times(33.0, 8.0, 1.0, 9.0)), FrameBottleneck::WAITING);
    EXPECT_EQ(JudgeFrame(Times(28.0, 27.0, 18.0, std::nullopt)), FrameBottleneck::UNKNOWN);

    auto first = Times(0.0, 30.0, 0.0, std::nullopt);
    first.intervalMs.reset();
    EXPECT_DOUBLE_EQ(first.FrameMs(), 30.0);
    EXPECT_EQ(JudgeFrame(first), FrameBottleneck::CPU);
}

/// @brief Names the category that grew, and falls back to the heaviest one without inventing growth.
TEST_F(ProfilerFrameSummaryTest, NamesTheCategoryThatGrewAndFallsBackToTheHeaviestOneWithoutInventingGrowth)
{
    editor::detail::MainThreadBreakdown usual;
    usual.available = true;
    usual.categoryMs[static_cast<size_t>(ProfilerCategoryId::RENDERING)] = 9.0;
    usual.categoryMs[static_cast<size_t>(ProfilerCategoryId::PHYSICS)] = 2.0;
    auto current = usual;
    current.categoryMs[static_cast<size_t>(ProfilerCategoryId::PHYSICS)] = 8.0;
    current.categoryMs[static_cast<size_t>(ProfilerCategoryId::WAITING)] = 30.0;

    const auto grown = editor::detail::FindLargestChange(current, usual, BUDGET_MS);
    ASSERT_TRUE(grown.has_value());
    EXPECT_EQ(grown->id, ProfilerCategoryId::PHYSICS);
    EXPECT_TRUE(grown->increased);
    EXPECT_DOUBLE_EQ(grown->baselineMs, 2.0);

    const auto steady = editor::detail::FindLargestChange(usual, usual, BUDGET_MS);
    ASSERT_TRUE(steady.has_value());
    EXPECT_EQ(steady->id, ProfilerCategoryId::RENDERING);
    EXPECT_FALSE(steady->increased);
    EXPECT_FALSE(editor::detail::FindLargestChange({}, usual, BUDGET_MS).has_value());
}

/// @brief Median baseline is not pulled up by the spike being investigated.
TEST_F(ProfilerFrameSummaryTest, MedianBaselineIsNotPulledUpByTheSpikeBeingInvestigated)
{
    std::deque<editor::detail::MainThreadBreakdown> frames(5);
    const double physics[] = {2.0, 2.2, 90.0, 1.8, 2.1};
    for (size_t index = 0; index < frames.size(); ++index) {
        frames[index].available = true;
        frames[index].elapsedMs = physics[index] + 10.0;
        frames[index].categoryMs[static_cast<size_t>(ProfilerCategoryId::PHYSICS)] = physics[index];
    }
    frames.emplace_back();

    const auto baseline = editor::detail::MedianBreakdown(frames);

    ASSERT_TRUE(baseline.available);
    EXPECT_NEAR(baseline.Of(ProfilerCategoryId::PHYSICS), 2.1, 1e-6);
    EXPECT_NEAR(baseline.elapsedMs, 12.1, 1e-5);
    EXPECT_FALSE(editor::detail::MedianBreakdown({}).available);
    EXPECT_FALSE(editor::detail::FiniteMedian({std::numeric_limits<float>::quiet_NaN()}).has_value());
}

/// @brief Heavy frames keep one peak per run, sorted by cost.
TEST_F(ProfilerFrameSummaryTest, HeavyFramesKeepOnePeakPerRunSortedByCost)
{
    const float missing = std::numeric_limits<float>::quiet_NaN();
    const std::vector<float> frames{10, 26, 30, 28, 10, 25, missing, 40, 10};

    EXPECT_EQ(editor::detail::FindHeavyFrames(frames, 25.0, 8), (std::vector<size_t>{7, 2, 5}));
    EXPECT_EQ(editor::detail::FindHeavyFrames(frames, 25.0, 1), (std::vector<size_t>{7}));
    EXPECT_TRUE(editor::detail::FindHeavyFrames(frames, 50.0, 8).empty());
}

} /// @note namespace fbzz::tests
