/// @file    ProfileRecorderTests.cpp
/// @brief   注入時計で階層、失効、障害復旧、上限と実測フレームの契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Core/Profiler/ProfileRecorder.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include "../../../../Core/src/Profiler/FrameTimelineStorage.hpp"
#include <vector>

namespace fbzz::tests {
namespace {
double s_profileTimeMs = 0.0;
size_t s_profileClockReads = 0;
double ReadProfileTime()
{
    ++s_profileClockReads;
    return s_profileTimeMs;
}
} /// @note namespace

class ProfileRecorderTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        s_profileTimeMs = 0.0;
        s_profileClockReads = 0;
    }
};

/// @brief Computes self and parent links without double counting.
TEST_F(ProfileRecorderTest, ComputesSelfAndParentLinksWithoutDoubleCounting)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(42, 0.0);
    const auto parent = recorder.Begin(1);
    s_profileTimeMs = 1.0;
    const auto child = recorder.Begin(2);
    s_profileTimeMs = 3.0;
    recorder.End(child);
    s_profileTimeMs = 5.0;
    recorder.End(parent);
    recorder.EndFrame();
    const auto& snapshot = recorder.GetSnapshot();
    ASSERT_EQ(snapshot.samples.size(), 2u);
    EXPECT_EQ(snapshot.applicationFrameSerial, 42u);
    EXPECT_EQ(snapshot.samples[1].parentSampleId, snapshot.samples[0].sampleId);
    EXPECT_DOUBLE_EQ(snapshot.samples[0].inclusiveMs, 5.0);
    EXPECT_DOUBLE_EQ(snapshot.samples[0].selfMs, 3.0);
    EXPECT_DOUBLE_EQ(snapshot.samples[1].selfMs, 2.0);
    EXPECT_DOUBLE_EQ(snapshot.scopeRootSumMs, 5.0);
    EXPECT_TRUE(snapshot.complete);
    EXPECT_FALSE(snapshot.wallFrameIntervalAvailable);
}

/// @brief Ignores foreign stale double and non LIFO tokens.
TEST_F(ProfileRecorderTest, IgnoresForeignStaleDoubleAndNonLifoTokens)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    profiler::ProfileRecorder foreign(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    foreign.BeginFrame(1, 0.0);
    const auto old = recorder.Begin(1);
    const auto foreignToken = foreign.Begin(9);
    recorder.End(foreignToken);
    recorder.SetRecordingImmediate(true);
    recorder.BeginFrame(2, 0.0);
    const auto parent = recorder.Begin(2);
    const auto child = recorder.Begin(3);
    recorder.End(old);
    recorder.End(parent);
    recorder.End(child);
    recorder.End(child);
    recorder.End(parent);
    recorder.EndFrame();
    foreign.End(foreignToken);
    foreign.EndFrame();
    ASSERT_EQ(recorder.GetSnapshot().samples.size(), 2u);
    EXPECT_TRUE(recorder.GetSnapshot().complete);
}

/// @brief Recovers only inner scopes and invalidates their tokens.
TEST_F(ProfileRecorderTest, RecoversOnlyInnerScopesAndInvalidatesTheirTokens)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    const auto outer = recorder.Begin(1);
    const auto checkpoint = recorder.Checkpoint();
    const auto interrupted = recorder.Begin(2);
    recorder.Recover(checkpoint);
    const auto next = recorder.Begin(3);
    recorder.End(interrupted);
    recorder.End(next);
    recorder.End(outer);
    recorder.EndFrame();
    const auto& snapshot = recorder.GetSnapshot();
    ASSERT_EQ(snapshot.samples.size(), 3u);
    EXPECT_EQ(snapshot.samples[1].status, profiler::ProfileSampleStatus::ABORTED);
    EXPECT_EQ(snapshot.samples[2].status, profiler::ProfileSampleStatus::COMPLETE);
    EXPECT_FALSE(snapshot.samples[0].selfAvailable);
    EXPECT_FALSE(snapshot.complete);
}

/// @brief Keeps parallel durations separate from self and instant events.
TEST_F(ProfileRecorderTest, KeepsParallelDurationsSeparateFromSelfAndInstantEvents)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    const auto parent = recorder.Begin(1);
    recorder.Push(2, 20.0, profiler::ProfileSampleKind::EXTERNAL_DURATION);
    recorder.Push(3, 0.0, profiler::ProfileSampleKind::INSTANT);
    s_profileTimeMs = 5.0;
    recorder.End(parent);
    recorder.EndFrame();
    const auto& snapshot = recorder.GetSnapshot();
    EXPECT_FALSE(snapshot.samples[0].selfAvailable);
    EXPECT_FALSE(snapshot.samples[1].startAvailable);
    EXPECT_FALSE(snapshot.samples[1].selfAvailable);
    EXPECT_TRUE(snapshot.samples[2].startAvailable);
    EXPECT_DOUBLE_EQ(snapshot.samples[0].inclusiveMs, 5.0);
    EXPECT_DOUBLE_EQ(snapshot.scopeRootSumMs, 5.0);
}

/// @brief Completes every retained sample once across faults filtering recovery and frame abort.
TEST_F(ProfileRecorderTest, CompletesEveryRetainedSampleOnceAcrossFaultsFilteringRecoveryAndFrameAbort)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    recorder.Begin(1);
    const auto faulted = recorder.Begin(2);
    recorder.End(faulted, profiler::ProfileSampleStatus::FAULTED);
    recorder.End(faulted);
    const auto filtered = recorder.Begin(0, false);
    recorder.Push(0, 0.0, profiler::ProfileSampleKind::INSTANT, false);
    recorder.End(filtered, profiler::ProfileSampleStatus::FAULTED);
    const auto checkpoint = recorder.Checkpoint();
    const auto interrupted = recorder.Begin(1);
    recorder.Push(3, 0.0, profiler::ProfileSampleKind::INSTANT);
    EXPECT_TRUE(recorder.Recover(checkpoint));
    recorder.End(interrupted);
    recorder.Push(4, 2.0, profiler::ProfileSampleKind::EXTERNAL_DURATION);
    recorder.EndFrame();

    const auto& snapshot = recorder.GetSnapshot();
    ASSERT_EQ(snapshot.samples.size(), 5u);
    EXPECT_EQ(snapshot.samples[0].completionOrder, 5u);
    EXPECT_EQ(snapshot.samples[1].completionOrder, 1u);
    EXPECT_EQ(snapshot.samples[2].completionOrder, 3u);
    EXPECT_EQ(snapshot.samples[3].completionOrder, 2u);
    EXPECT_EQ(snapshot.samples[4].completionOrder, 4u);
    EXPECT_EQ(snapshot.samples[0].status, profiler::ProfileSampleStatus::ABORTED);
    EXPECT_EQ(snapshot.samples[1].status, profiler::ProfileSampleStatus::FAULTED);
    EXPECT_EQ(snapshot.samples[2].status, profiler::ProfileSampleStatus::ABORTED);
    EXPECT_EQ(snapshot.faultedSampleCount, 2u);
    EXPECT_EQ(snapshot.abortedSampleCount, 2u);
    EXPECT_EQ(snapshot.filteredSampleCount, 2u);
    EXPECT_EQ(snapshot.droppedSampleCount, 0u);
    EXPECT_FALSE(snapshot.complete);
    recorder.BeginFrame(2, 0.0);
    recorder.Push(1, 0.0, profiler::ProfileSampleKind::INSTANT);
    recorder.EndFrame();
    ASSERT_EQ(recorder.GetSnapshot().samples.size(), 1u);
    EXPECT_EQ(recorder.GetSnapshot().samples[0].completionOrder, 1u);
    EXPECT_EQ(recorder.GetSnapshot().faultedSampleCount, 0u);
    EXPECT_EQ(recorder.GetSnapshot().abortedSampleCount, 0u);
    EXPECT_TRUE(recorder.GetSnapshot().complete);
}

/// @brief Bounds output while keeping saved parent and end correspondence.
TEST_F(ProfileRecorderTest, BoundsOutputWhileKeepingSavedParentAndEndCorrespondence)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    const auto parent = recorder.Begin(1);
    for (size_t i = 1; i < profiler::ProfileRecorder::MAX_SAMPLES; ++i)
        recorder.Push(2, 0.0, profiler::ProfileSampleKind::INSTANT);
    const auto dropped = recorder.Begin(3);
    recorder.End(dropped);
    recorder.End(parent);
    recorder.EndFrame();
    const auto& snapshot = recorder.GetSnapshot();
    EXPECT_EQ(snapshot.samples.size(), profiler::ProfileRecorder::MAX_SAMPLES);
    EXPECT_EQ(snapshot.droppedSampleCount, 1u);
    EXPECT_FALSE(snapshot.complete);
    EXPECT_EQ(snapshot.samples[0].status, profiler::ProfileSampleStatus::COMPLETE);
    for (size_t i = 1; i < snapshot.samples.size(); ++i)
        EXPECT_EQ(snapshot.samples[i].parentSampleId, snapshot.samples[0].sampleId);
}

/// @brief Restores suppression checkpoint without closing saved ancestor.
TEST_F(ProfileRecorderTest, RestoresSuppressionCheckpointWithoutClosingSavedAncestor)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    std::vector<profiler::ProfileToken> tokens;
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH; ++i) tokens.push_back(recorder.Begin(1));
    const auto checkpoint = recorder.Checkpoint();
    const auto lost = recorder.Begin(2);
    const auto lostChild = recorder.Begin(3);
    recorder.Recover(checkpoint);
    const auto next = recorder.Begin(4);
    recorder.End(lostChild);
    recorder.End(lost);
    recorder.End(next);
    for (auto it = tokens.rbegin(); it != tokens.rend(); ++it) recorder.End(*it);
    recorder.EndFrame();
    const auto& snapshot = recorder.GetSnapshot();
    EXPECT_EQ(snapshot.samples.size(), profiler::ProfileRecorder::MAX_DEPTH);
    EXPECT_EQ(snapshot.droppedSampleCount, 3u);
    EXPECT_FALSE(snapshot.complete);
    EXPECT_EQ(snapshot.samples.front().status, profiler::ProfileSampleStatus::COMPLETE);
}

/// @brief Applies recording and clear at boundaries and counts unframed calls.
TEST_F(ProfileRecorderTest, AppliesRecordingAndClearAtBoundariesAndCountsUnframedCalls)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.Begin(1);
    recorder.BeginFrame(1, 0.0);
    const auto token = recorder.Begin(1);
    recorder.RequestRecording(false);
    EXPECT_TRUE(recorder.IsRecording());
    recorder.End(token);
    recorder.EndFrame();
    EXPECT_EQ(recorder.GetSnapshot().unframedInvocationCount, 1u);
    const auto session = recorder.GetSnapshot().captureSessionId;
    recorder.BeginFrame(2, 10.0);
    EXPECT_FALSE(recorder.IsRecording());
    EXPECT_FALSE(recorder.GetSnapshot().available);
    recorder.RequestRecording(true);
    recorder.BeginFrame(3, 20.0);
    s_profileTimeMs = 20.0;
    recorder.EndFrame();
    EXPECT_GT(recorder.GetSnapshot().captureSessionId, session);
    EXPECT_FALSE(recorder.GetSnapshot().wallFrameIntervalAvailable);
    recorder.BeginFrame(4, 30.0);
    s_profileTimeMs = 32.0;
    recorder.EndFrame();
    EXPECT_DOUBLE_EQ(recorder.GetSnapshot().wallFrameIntervalMs, 10.0);
    EXPECT_DOUBLE_EQ(recorder.GetSnapshot().cpuFrameElapsedMs, 2.0);
    recorder.RequestClear();
    recorder.BeginFrame(5, 40.0);
    s_profileTimeMs = 40.0;
    recorder.EndFrame();
    EXPECT_TRUE(recorder.GetSnapshot().samples.empty());
    EXPECT_FALSE(recorder.GetSnapshot().wallFrameIntervalAvailable);
}

/// @brief Old raii token cannot close scope after immediate reset.
TEST_F(ProfileRecorderTest, OldRaiiTokenCannotCloseScopeAfterImmediateReset)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    {
        profiler::ProfileScope invalidated{profiler::ProfilerMarker("old")};
        profiler::Profiler::SetEnabled(false);
        profiler::Profiler::SetEnabled(true);
        profiler::Profiler::BeginFrame();
        profiler::Profiler::BeginSample(profiler::ProfilerMarker("new"));
    }
    profiler::Profiler::EndSample();
    profiler::Profiler::EndFrame();
    ASSERT_EQ(profiler::Profiler::GetSnapshot().samples.size(), 1u);
    EXPECT_TRUE(profiler::Profiler::GetSnapshot().complete);
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Foreign checkpoint does not change facade manual stack.
TEST_F(ProfileRecorderTest, ForeignCheckpointDoesNotChangeFacadeManualStack)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    profiler::Profiler::BeginSample(profiler::ProfilerMarker("parent"));
    profiler::ProfileRecorder foreign(true, ReadProfileTime);
    foreign.BeginFrame(1, 0.0);
    profiler::Profiler::Recover({.recorder = foreign.Checkpoint()});
    profiler::Profiler::EndSample();
    profiler::Profiler::EndFrame();
    ASSERT_EQ(profiler::Profiler::GetSnapshot().samples.size(), 1u);
    EXPECT_TRUE(profiler::Profiler::GetSnapshot().complete);
    foreign.EndFrame();
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Manual depth overflow ends without aborting saved scopes.
TEST_F(ProfileRecorderTest, ManualDepthOverflowEndsWithoutAbortingSavedScopes)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 10; ++i)
        profiler::Profiler::BeginSample(profiler::ProfilerMarker("deep"));
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 10; ++i)
        profiler::Profiler::EndSample();
    profiler::Profiler::EndFrame();
    const auto& snapshot = profiler::Profiler::GetSnapshot();
    EXPECT_EQ(snapshot.samples.size(), profiler::ProfileRecorder::MAX_DEPTH);
    EXPECT_EQ(snapshot.droppedSampleCount, 10u);
    EXPECT_EQ(snapshot.samples.front().status, profiler::ProfileSampleStatus::COMPLETE);
    EXPECT_FALSE(snapshot.complete);
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Owns legacy marker names beyond caller buffer mutation.
TEST_F(ProfileRecorderTest, OwnsLegacyMarkerNamesBeyondCallerBufferMutation)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    char name[] = "Owned";
    profiler::Profiler::PushMarker(profiler::ProfilerMarker(name));
    name[0] = 'X';
    profiler::Profiler::EndFrame();
    ASSERT_EQ(profiler::Profiler::GetLastFrameRecords().size(), 1u);
    EXPECT_STREQ(profiler::Profiler::GetLastFrameRecords()[0].name, "Owned");
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Facade recovery preserves compatibility overflow outside fault boundary.
TEST_F(ProfileRecorderTest, FacadeRecoveryPreservesCompatibilityOverflowOutsideFaultBoundary)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 2; ++i)
        profiler::Profiler::BeginSample(profiler::ProfilerMarker("outside"));
    const auto checkpoint = profiler::Profiler::Checkpoint();
    EXPECT_EQ(checkpoint.compatStackSize, profiler::ProfileRecorder::MAX_DEPTH);
    EXPECT_EQ(checkpoint.compatSuppressedDepth, 2u);
    profiler::Profiler::BeginSample(profiler::ProfilerMarker("interrupted-compat"));
    const auto interrupted = profiler::Profiler::BeginScope(profiler::ProfilerMarker("interrupted-native"));
    profiler::Profiler::Recover(checkpoint);
    profiler::Profiler::EndScope(interrupted);
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 2; ++i)
        profiler::Profiler::EndSample();
    const auto next = profiler::Profiler::BeginScope(profiler::ProfilerMarker("next-root"));
    EXPECT_EQ(next.depth, 0u);
    profiler::Profiler::EndScope(next);
    profiler::Profiler::EndFrame();
    const auto& snapshot = profiler::Profiler::GetSnapshot();
    EXPECT_EQ(snapshot.samples.size(), profiler::ProfileRecorder::MAX_DEPTH + 1);
    EXPECT_EQ(snapshot.droppedSampleCount, 4u);
    for (const auto& sample : snapshot.samples) EXPECT_EQ(sample.status, profiler::ProfileSampleStatus::COMPLETE);
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Facade recovery separates native suppression from compatibility overflow depth.
TEST_F(ProfileRecorderTest, FacadeRecoverySeparatesNativeSuppressionFromCompatibilityOverflowDepth)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    const auto nativeParent = profiler::Profiler::BeginScope(profiler::ProfilerMarker("native-parent"));
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 2; ++i)
        profiler::Profiler::BeginSample(profiler::ProfilerMarker("compat-child"));
    const auto nativeSuppressed = profiler::Profiler::BeginScope(profiler::ProfilerMarker("native-suppressed"));
    const auto checkpoint = profiler::Profiler::Checkpoint();
    EXPECT_EQ(checkpoint.recorder.suppressionDepth, 4u);
    EXPECT_EQ(checkpoint.compatSuppressedDepth, 2u);
    for (size_t i = 0; i < 2; ++i) profiler::Profiler::BeginSample(profiler::ProfilerMarker("lost-compat"));
    const auto lost = profiler::Profiler::BeginScope(profiler::ProfilerMarker("lost-native"));
    profiler::Profiler::Recover(checkpoint);
    profiler::Profiler::EndScope(lost);
    profiler::Profiler::EndScope(nativeSuppressed);
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 2; ++i)
        profiler::Profiler::EndSample();
    profiler::Profiler::EndScope(nativeParent);
    const auto next = profiler::Profiler::BeginScope(profiler::ProfilerMarker("next-native-root"));
    EXPECT_EQ(next.depth, 0u);
    profiler::Profiler::EndScope(next);
    profiler::Profiler::EndFrame();
    const auto& snapshot = profiler::Profiler::GetSnapshot();
    EXPECT_EQ(snapshot.samples.size(), profiler::ProfileRecorder::MAX_DEPTH + 1);
    EXPECT_EQ(snapshot.droppedSampleCount, 7u);
    for (const auto& sample : snapshot.samples) EXPECT_EQ(sample.status, profiler::ProfileSampleStatus::COMPLETE);
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Facade recovery rejects checkpoint from completed overflow branch.
TEST_F(ProfileRecorderTest, FacadeRecoveryRejectsCheckpointFromCompletedOverflowBranch)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 1; ++i)
        profiler::Profiler::BeginSample(profiler::ProfilerMarker("outside"));
    const auto stale = profiler::Profiler::Checkpoint();
    profiler::Profiler::EndSample();
    profiler::Profiler::BeginSample(profiler::ProfilerMarker("new-overflow"));
    profiler::Profiler::BeginSample(profiler::ProfilerMarker("new-overflow-child"));
    profiler::Profiler::Recover(stale);
    const auto current = profiler::Profiler::Checkpoint();
    EXPECT_EQ(current.compatSuppressedDepth, 2u);
    EXPECT_NE(current.compatOverflowScopeId, stale.compatOverflowScopeId);
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 2; ++i)
        profiler::Profiler::EndSample();
    const auto next = profiler::Profiler::BeginScope(profiler::ProfilerMarker("next-root"));
    EXPECT_EQ(next.depth, 0u);
    profiler::Profiler::EndScope(next);
    profiler::Profiler::EndFrame();
    const auto& snapshot = profiler::Profiler::GetSnapshot();
    EXPECT_EQ(snapshot.samples.size(), profiler::ProfileRecorder::MAX_DEPTH + 1);
    EXPECT_EQ(snapshot.droppedSampleCount, 3u);
    for (const auto& sample : snapshot.samples) EXPECT_EQ(sample.status, profiler::ProfileSampleStatus::COMPLETE);
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Rejects closed suppression checkpoint after new deeper branch.
TEST_F(ProfileRecorderTest, RejectsClosedSuppressionCheckpointAfterNewDeeperBranch)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    std::vector<profiler::ProfileToken> parents;
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH; ++i) parents.push_back(recorder.Begin(1));
    const auto ended = recorder.Begin(2);
    const auto stale = recorder.Checkpoint();
    recorder.End(ended);
    const auto current = recorder.Begin(3);
    const auto child = recorder.Begin(4);
    EXPECT_FALSE(recorder.Recover(stale));
    recorder.End(child);
    recorder.End(current);
    for (auto it = parents.rbegin(); it != parents.rend(); ++it) recorder.End(*it);
    recorder.EndFrame();
    for (const auto& sample : recorder.GetSnapshot().samples) EXPECT_EQ(sample.status, profiler::ProfileSampleStatus::COMPLETE);
}

/// @brief Rejects ended nested anchor while keeping same suppression root alive.
TEST_F(ProfileRecorderTest, RejectsEndedNestedAnchorWhileKeepingSameSuppressionRootAlive)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    std::vector<profiler::ProfileToken> parents;
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH; ++i) parents.push_back(recorder.Begin(1));
    const auto root = recorder.Begin(2);
    const auto rootCheckpoint = recorder.Checkpoint();
    const auto ended = recorder.Begin(3);
    const auto stale = recorder.Checkpoint();
    recorder.End(ended);
    const auto current = recorder.Begin(4);
    const auto child = recorder.Begin(5);
    EXPECT_FALSE(recorder.Recover(stale));
    recorder.End(child);
    recorder.End(current);
    EXPECT_TRUE(recorder.Recover(rootCheckpoint));
    recorder.End(root);
    for (auto it = parents.rbegin(); it != parents.rend(); ++it) recorder.End(*it);
    recorder.EndFrame();
    for (const auto& sample : recorder.GetSnapshot().samples) EXPECT_EQ(sample.status, profiler::ProfileSampleStatus::COMPLETE);
}

/// @brief Bounds suppression anchors and preserves existing outer recovery.
TEST_F(ProfileRecorderTest, BoundsSuppressionAnchorsAndPreservesExistingOuterRecovery)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    std::vector<profiler::ProfileToken> parents;
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH; ++i) parents.push_back(recorder.Begin(1));
    const auto root = recorder.Begin(2);
    const auto saved = recorder.Checkpoint();
    for (size_t i = 1; i < profiler::ProfileRecorder::MAX_SAMPLES; ++i) {
        recorder.Begin(3);
        EXPECT_NE(recorder.Checkpoint().recorderId, 0u);
    }
    const auto untracked = recorder.Begin(4);
    const auto capacityCheckpoint = recorder.Checkpoint();
    EXPECT_EQ(capacityCheckpoint.recorderId, 0u);
    EXPECT_FALSE(recorder.Recover(capacityCheckpoint));
    EXPECT_TRUE(recorder.Recover(saved));
    recorder.End(untracked);
    recorder.End(root);
    for (auto it = parents.rbegin(); it != parents.rend(); ++it) recorder.End(*it);
    recorder.EndFrame();
    EXPECT_EQ(recorder.GetSnapshot().samples.size(), profiler::ProfileRecorder::MAX_DEPTH);
    EXPECT_EQ(recorder.GetSnapshot().droppedSampleCount, profiler::ProfileRecorder::MAX_SAMPLES + 1);
    for (const auto& sample : recorder.GetSnapshot().samples) EXPECT_EQ(sample.status, profiler::ProfileSampleStatus::COMPLETE);
}

/// @brief Bounds owned string capacities and retires unused marker strings.
TEST_F(ProfileRecorderTest, BoundsOwnedStringCapacitiesAndRetiresUnusedMarkerStrings)
{
    const bool enabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(false);
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    const std::string category(127, 'c');
    std::string first;
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_SAMPLES; ++i) {
        std::string name(129, 'n');
        const auto suffix = std::to_string(i);
        name.replace(0, suffix.size(), suffix);
        if (i == 0) {
            first = name;
        }
        profiler::Profiler::PushMarker(profiler::ProfilerMarker(name.c_str(), category.c_str()));
    }
    profiler::Profiler::EndFrame();
    size_t ownedBytes = 0;
    for (const auto& descriptor : profiler::Profiler::GetSnapshot().descriptors)
        ownedBytes += descriptor.name.capacity() + 1 + descriptor.category.capacity() + 1;
    EXPECT_LE(ownedBytes, size_t{1024 * 1024});
    EXPECT_GT(profiler::Profiler::GetSnapshot().droppedSampleCount, 0u);
    profiler::Profiler::BeginFrame();
    profiler::Profiler::PushMarker(profiler::ProfilerMarker(first.c_str(), category.c_str()));
    profiler::Profiler::EndFrame();
    EXPECT_EQ(profiler::Profiler::GetSnapshot().descriptors.size(), 1u);
    profiler::Profiler::BeginFrame();
    const std::string large(256 * 1024, 'L');
    profiler::Profiler::PushMarker(profiler::ProfilerMarker(large.c_str(), category.c_str()));
    profiler::Profiler::EndFrame();
    EXPECT_EQ(profiler::Profiler::GetSnapshot().droppedSampleCount, 0u);
    EXPECT_EQ(profiler::Profiler::GetSnapshot().descriptors.size(), 1u);
    profiler::Profiler::SetEnabled(enabled);
}

/// @brief Filtered scopes skip the clock and keep matching children and parent correspondence.
TEST_F(ProfileRecorderTest, FilteredScopesSkipTheClockAndKeepMatchingChildrenAndParentCorrespondence)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0);
    const auto root = recorder.Begin(1);
    s_profileTimeMs = 1;
    const auto excluded = recorder.Begin(0, false);
    const auto checkpoint = recorder.Checkpoint();
    recorder.Push(0, 10, profiler::ProfileSampleKind::EXTERNAL_DURATION, false);
    EXPECT_EQ(s_profileClockReads, 1u);
    const auto child = recorder.Begin(2);
    s_profileTimeMs = 3;
    recorder.End(child);
    EXPECT_TRUE(recorder.Recover(checkpoint));
    recorder.End(excluded);
    s_profileTimeMs = 5;
    recorder.End(root);
    recorder.EndFrame();
    const auto& snapshot = recorder.GetSnapshot();
    ASSERT_EQ(snapshot.samples.size(), 2u);
    EXPECT_EQ(snapshot.samples[1].parentSampleId, snapshot.samples[0].sampleId);
    EXPECT_EQ(snapshot.samples[1].depth, 1u);
    EXPECT_DOUBLE_EQ(snapshot.samples[0].inclusiveMs, 5);
    EXPECT_DOUBLE_EQ(snapshot.samples[1].inclusiveMs, 2);
    EXPECT_FALSE(snapshot.samples[0].selfAvailable);
    EXPECT_TRUE(snapshot.samples[1].selfAvailable);
    EXPECT_TRUE(snapshot.complete);
    EXPECT_EQ(snapshot.filteredSampleCount, 2u);
    EXPECT_EQ(snapshot.droppedSampleCount, 0u);
    EXPECT_EQ(s_profileClockReads, 5u);
}

/// @brief Explains capacity depth descriptor and unclosed scope loss and resets counters.
TEST_F(ProfileRecorderTest, ExplainsCapacityDepthDescriptorAndUnclosedScopeLossAndResetsCounters)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0);
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_SAMPLES + 3; ++i)
        recorder.Push(1, 0, profiler::ProfileSampleKind::INSTANT);
    const auto rejected = recorder.Begin(0);
    recorder.End(rejected);
    std::vector<profiler::ProfileToken> stack;
    for (size_t i = 0; i < profiler::ProfileRecorder::MAX_DEPTH + 1; ++i) stack.push_back(recorder.Begin(1));
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) recorder.End(*it);
    recorder.EndFrame();
    const auto& lost = recorder.GetSnapshot();
    EXPECT_FALSE(lost.complete);
    EXPECT_EQ(lost.sampleCapacity, profiler::ProfileRecorder::MAX_SAMPLES);
    EXPECT_EQ(lost.capacityDroppedSampleCount, 3u + profiler::ProfileRecorder::MAX_DEPTH);
    EXPECT_EQ(lost.depthDroppedSampleCount, 1u);
    EXPECT_EQ(lost.descriptorDroppedSampleCount, 1u);
    EXPECT_EQ(lost.droppedSampleCount, lost.capacityDroppedSampleCount + lost.depthDroppedSampleCount + lost.descriptorDroppedSampleCount);
    recorder.BeginFrame(2, 0);
    recorder.Begin(0, false);
    recorder.EndFrame();
    EXPECT_EQ(recorder.GetSnapshot().filteredSampleCount, 1u);
    EXPECT_EQ(recorder.GetSnapshot().abortedSampleCount, 1u);
    EXPECT_EQ(recorder.GetSnapshot().droppedSampleCount, 0u);
    EXPECT_FALSE(recorder.GetSnapshot().complete);
    recorder.BeginFrame(3, 0);
    recorder.EndFrame();
    EXPECT_EQ(recorder.GetSnapshot().filteredSampleCount, 0u);
    EXPECT_EQ(recorder.GetSnapshot().abortedSampleCount, 0u);
    EXPECT_TRUE(recorder.GetSnapshot().complete);
}

/// @brief Keeps thousands of frames bounded and distinguishes zero from periodic loss and recovery.
TEST_F(ProfileRecorderTest, KeepsThousandsOfFramesBoundedAndDistinguishesZeroFromPeriodicLossAndRecovery)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    for (uint64_t serial = 1; serial <= 2048; ++serial) {
        const double start = static_cast<double>(serial * 10);
        const bool filteredParent = serial % 19 == 0;
        const bool overflow = serial % 127 == 0;
        const bool unclosed = serial % 181 == 0;
        if (serial % 113 == 0) {
            recorder.RequestClear();
        }
        s_profileTimeMs = start;
        recorder.BeginFrame(serial, start);
        const auto outer = recorder.Begin(1, !filteredParent);
        s_profileTimeMs = start + 1.0;
        const auto child = recorder.Begin(2);
        if (!unclosed) {
            s_profileTimeMs = start + 6.0;
            recorder.End(child);
            s_profileTimeMs = start + 7.0;
            recorder.End(outer);
        }
        if (overflow) {
            const size_t existing = filteredParent ? 1 : 2;
            for (size_t index = existing; index <= profiler::ProfileRecorder::MAX_SAMPLES; ++index)
                recorder.Push(3, 0.0, profiler::ProfileSampleKind::INSTANT);
        }
        s_profileTimeMs = start + 7.0;
        recorder.EndFrame();
        const auto& snapshot = recorder.GetSnapshot();
        EXPECT_EQ(snapshot.applicationFrameSerial, serial);
        EXPECT_EQ(snapshot.complete, !overflow && !unclosed);
        EXPECT_EQ(snapshot.recordedSampleCount, overflow ? profiler::ProfileRecorder::MAX_SAMPLES : (filteredParent ? 1u : 2u));
        EXPECT_EQ(snapshot.droppedSampleCount, overflow ? 1u : 0u);
        EXPECT_EQ(snapshot.capacityDroppedSampleCount, overflow ? 1u : 0u);
        EXPECT_EQ(snapshot.abortedSampleCount, unclosed ? 2u : 0u);
        EXPECT_EQ(snapshot.filteredSampleCount, filteredParent ? 1u : 0u);
        EXPECT_DOUBLE_EQ(snapshot.cpuFrameElapsedMs, 7.0);
        if (!unclosed) {
            const auto& measured = snapshot.samples[filteredParent ? 0 : 1];
            EXPECT_DOUBLE_EQ(measured.inclusiveMs, 5.0);
            EXPECT_TRUE(measured.selfAvailable);
        }
        if (overflow) {
            const auto& zero = snapshot.samples.back();
            EXPECT_EQ(zero.sampleKind, profiler::ProfileSampleKind::INSTANT);
            EXPECT_DOUBLE_EQ(zero.inclusiveMs, 0.0);
            EXPECT_TRUE(zero.selfAvailable);
        }
        EXPECT_EQ(recorder.GetSnapshot().samples.size(), snapshot.recordedSampleCount);
    }
}


/// @brief Nested inclusive sum is not the frame elapsed.
TEST_F(ProfileRecorderTest, NestedInclusiveSumIsNotTheFrameElapsed)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    const auto parent = recorder.Begin(1);
    s_profileTimeMs = 1.0;
    const auto child = recorder.Begin(2);
    s_profileTimeMs = 3.0;
    recorder.End(child);
    s_profileTimeMs = 5.0;
    recorder.End(parent);
    s_profileTimeMs = 10.0;
    recorder.EndFrame();
    const auto& frame = recorder.GetSnapshot();
    ASSERT_EQ(frame.samples.size(), 2u);
    EXPECT_TRUE(frame.complete);
    EXPECT_DOUBLE_EQ(frame.cpuFrameElapsedMs, 10.0);
    EXPECT_DOUBLE_EQ(frame.scopeRootSumMs, 5.0);
    EXPECT_DOUBLE_EQ(frame.samples[0].inclusiveMs + frame.samples[1].inclusiveMs, 7.0);
    EXPECT_DOUBLE_EQ(frame.samples[0].selfMs + frame.samples[1].selfMs, 5.0);
}

/// @brief Parallel execution and queue wait sums can exceed frame elapsed.
TEST_F(ProfileRecorderTest, ParallelExecutionAndQueueWaitSumsCanExceedFrameElapsed)
{
    profiler::ProfileRecorder recorder(true, ReadProfileTime);
    recorder.BeginFrame(1, 0.0);
    for (uint64_t task = 1; task <= 4; ++task)
        recorder.Push(task, 50.0, profiler::ProfileSampleKind::EXTERNAL_DURATION);
    recorder.Push(5, 25.0, profiler::ProfileSampleKind::EXTERNAL_DURATION);
    recorder.Push(6, 25.0, profiler::ProfileSampleKind::EXTERNAL_DURATION);
    s_profileTimeMs = 50.0;
    recorder.EndFrame();
    const auto& frame = recorder.GetSnapshot();
    EXPECT_DOUBLE_EQ(frame.cpuFrameElapsedMs, 50.0);
    EXPECT_DOUBLE_EQ(frame.scopeRootSumMs, 250.0);
    EXPECT_TRUE(frame.complete);
    for (const auto& sample : frame.samples) {
        EXPECT_FALSE(sample.startAvailable);
        EXPECT_FALSE(sample.selfAvailable);
    }
}

class FrameTimelineTest : public testkit::EngineFixture {};

/// @brief Keeps the preceding warmup frame and the closing next begin.
TEST_F(FrameTimelineTest, KeepsThePrecedingWarmupFrameAndTheClosingNextBegin)
{
    using profiler::frame_timeline::detail::FrameRole;
    profiler::frame_timeline::detail::FrameWindow window(2, 2);
    EXPECT_EQ(window.Next(), FrameRole::UNSELECTED);
    EXPECT_EQ(window.Next(), FrameRole::LEADING);
    EXPECT_EQ(window.Next(), FrameRole::SAMPLE);
    EXPECT_EQ(window.Next(), FrameRole::SAMPLE);
    EXPECT_EQ(window.Next(), FrameRole::CLOSING_ANCHOR);
    EXPECT_EQ(window.Next(), FrameRole::FINISHED);
    EXPECT_EQ(window.Seen(), 6u);
}

/// @brief Zero warmup begins with a sample and still closes its forward interval.
TEST_F(FrameTimelineTest, ZeroWarmupBeginsWithASampleAndStillClosesItsForwardInterval)
{
    using profiler::frame_timeline::detail::FrameRole;
    profiler::frame_timeline::detail::FrameWindow window(0, 1);
    EXPECT_EQ(window.Next(), FrameRole::SAMPLE);
    EXPECT_EQ(window.Next(), FrameRole::CLOSING_ANCHOR);
    EXPECT_EQ(window.Next(), FrameRole::FINISHED);
}

/// @brief Full passive window has exactly six thousand samples without selecting by timing.
TEST_F(FrameTimelineTest, FullPassiveWindowHasExactlySixThousandSamplesWithoutSelectingByTiming)
{
    using profiler::frame_timeline::detail::FrameRole;
    profiler::frame_timeline::detail::FrameWindow window(120, 6000);
    size_t leading = 0, samples = 0, anchors = 0;
    for (size_t index = 0; index < 6122; ++index) {
        const auto role = window.Next();
        leading += role == FrameRole::LEADING;
        samples += role == FrameRole::SAMPLE;
        anchors += role == FrameRole::CLOSING_ANCHOR;
    }
    EXPECT_EQ(leading, 1u);
    EXPECT_EQ(samples, 6000u);
    EXPECT_EQ(anchors, 1u);
}

/// @brief Joins CPU and tail to the following passive wall row.
TEST_F(FrameTimelineTest, JoinsCpuAndTailToTheFollowingPassiveWallRow)
{
    const profiler::frame_timeline::detail::FrameTimes frame{100, 107, 112, true, true};
    EXPECT_TRUE(frame.CpuAvailable());
    EXPECT_TRUE(frame.IntervalAvailable());
    EXPECT_TRUE(frame.TailAvailable());
    EXPECT_EQ(frame.CpuTicks(), 7u);
    EXPECT_EQ(frame.TailTicks(), 5u);
    EXPECT_EQ(frame.IntervalTicks(), 12u);
    EXPECT_EQ(frame.CpuTicks() + frame.TailTicks(), frame.IntervalTicks());
}

/// @brief Missing end or next begin remains unavailable instead of becoming a zero cost.
TEST_F(FrameTimelineTest, MissingEndOrNextBeginRemainsUnavailableInsteadOfBecomingAZeroCost)
{
    const profiler::frame_timeline::detail::FrameTimes noEnd{100, 0, 112, false, true};
    EXPECT_FALSE(noEnd.CpuAvailable());
    EXPECT_TRUE(noEnd.IntervalAvailable());
    EXPECT_FALSE(noEnd.TailAvailable());
    const profiler::frame_timeline::detail::FrameTimes noNextBegin{100, 107, 0, true, false};
    EXPECT_TRUE(noNextBegin.CpuAvailable());
    EXPECT_FALSE(noNextBegin.IntervalAvailable());
    EXPECT_FALSE(noNextBegin.TailAvailable());
}

/// @brief Regressing clock or an end after the next begin rejects the tail.
TEST_F(FrameTimelineTest, RegressingClockOrAnEndAfterTheNextBeginRejectsTheTail)
{
    const profiler::frame_timeline::detail::FrameTimes regressing{100, 99, 112, true, true};
    EXPECT_FALSE(regressing.CpuAvailable());
    EXPECT_FALSE(regressing.TailAvailable());
    const profiler::frame_timeline::detail::FrameTimes overlapping{100, 114, 112, true, true};
    EXPECT_TRUE(overlapping.CpuAvailable());
    EXPECT_TRUE(overlapping.IntervalAvailable());
    EXPECT_FALSE(overlapping.TailAvailable());
}

/// @brief Event capacity counts drops without returning an out-of-range publication slot.
TEST_F(FrameTimelineTest, EventCapacityCountsDropsWithoutReturningAnOutOfRangePublicationSlot)
{
    std::atomic<uint64_t> attempted{0}, dropped{0};
    EXPECT_EQ(profiler::frame_timeline::detail::ReserveBounded(attempted, 2, dropped), 0u);
    EXPECT_EQ(profiler::frame_timeline::detail::ReserveBounded(attempted, 2, dropped), 1u);
    EXPECT_EQ(profiler::frame_timeline::detail::ReserveBounded(attempted, 2, dropped), UINT64_MAX);
    EXPECT_EQ(profiler::frame_timeline::detail::ReserveBounded(attempted, 2, dropped), UINT64_MAX);
    EXPECT_EQ(attempted.load(), 4u);
    EXPECT_EQ(dropped.load(), 2u);
}

/// @brief Zero capacity cannot publish or silently lose the drop.
TEST_F(FrameTimelineTest, ZeroCapacityCannotPublishOrSilentlyLoseTheDrop)
{
    std::atomic<uint64_t> attempted{0}, dropped{0};
    EXPECT_EQ(profiler::frame_timeline::detail::ReserveBounded(attempted, 0, dropped), UINT64_MAX);
    EXPECT_EQ(attempted.load(), 1u);
    EXPECT_EQ(dropped.load(), 1u);
}

} /// @note namespace fbzz::tests
