/// @file    CrowdSimulationTests.cpp
/// @brief   Crowd budget, perception, threat latency, replay and continuous movement contracts.
/// @author  Hasegawa Jin
/// @date    2026-10-11
#include <TestKit/Fixture.hpp>
#include <TestKit/Assertions/Approx.hpp>
#include <Engine/AI/CrowdSimulation.hpp>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace fbzz::tests {
class CrowdSimulationTest : public testkit::Fixture {
protected:
    ai::CrowdSettings settings;
    std::vector<ai::CrowdProfile> profiles{ai::CrowdProfile{}};
    std::vector<ai::CrowdAgent> input, output;
    ai::CrowdWorkspace workspace;
    ai::CrowdStats stats;
    void Populate(std::size_t count) {
        settings.minimum = {-100, -100, -100};
        settings.maximum = {100, 100, 100};
        settings.deltaSeconds = 1.0f / 60;
        input.resize(count);
        output.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto& a = input[i];
            a.seed = static_cast<std::uint32_t>(i + 1);
            a.floor = -100;
            a.ceiling = 100;
            a.goal = {10, 0, 10};
            a.position = {static_cast<float>(i % 10), static_cast<float>((i / 10) % 10), static_cast<float>(i / 100)};
        }
    }
    bool Step(std::span<const ai::CrowdThreat> threats = {}, std::span<const ai::CrowdObstacle> obstacles = {}) {
        return ai::StepCrowd({settings, profiles, input, threats, obstacles}, output, stats, workspace);
    }
    void Advance()
    {
        input.swap(output);
        settings.decisionCursor = stats.decisionCursor;
    }
};

/// @brief Thousand agents respect candidate and decision budgets.
TEST_F(CrowdSimulationTest, ThousandAgentsRespectCandidateAndDecisionBudgets) {
    Populate(1000);
    settings.maximumDecisions = 128;
    ASSERT_TRUE(Step());
    EXPECT_EQ(stats.decisions, 128U);
    EXPECT_EQ(stats.deferredDecisions, 872U);
    EXPECT_LE(stats.candidateTests, stats.decisions * settings.candidateLimit);
    EXPECT_LE(stats.neighbors, stats.decisions * settings.neighborLimit);
    EXPECT_GT(stats.occupiedCells, 0U);
}
/// @brief Long frame retains decision and threat clock while clamping movement.
TEST_F(CrowdSimulationTest, LongFrameRetainsDecisionAndThreatClockWhileClampingMovement) {
    Populate(1);
    settings.deltaSeconds = 0.5f;
    settings.maximumDelta = 0.1f;
    settings.maximumDecisions = 0;
    input[0].decisionIn = 1;
    input[0].decisionAge = 2;
    input[0].threatIn = 1;
    input[0].fear = 1;
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(output[0].decisionIn, 0.5f);
    EXPECT_FLOAT_EQ(output[0].decisionAge, 2.5f);
    EXPECT_FLOAT_EQ(output[0].threatIn, 0.5f);
    EXPECT_FLOAT_EQ(output[0].fear, 1 - settings.fearDecay * 0.5f);
    EXPECT_LE(output[0].velocity.Length(), profiles[0].maximumAcceleration * settings.maximumDelta + 0.00001f);
}
/// @brief Round robin budget does not starve due agents.
TEST_F(CrowdSimulationTest, RoundRobinBudgetDoesNotStarveDueAgents) {
    Populate(1000);
    settings.maximumDecisions = 100;
    settings.nearInterval = settings.midInterval = settings.farInterval = 0;
    std::vector<bool> seen(1000);
    for (int step = 0; step < 10; ++step) {
        ASSERT_TRUE(Step());
        for (std::size_t i = 0; i < input.size(); ++i) if (output[i].decisionAge == 0) seen[i] = true;
        Advance();
    }
    EXPECT_TRUE(std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }));
}
/// @brief Wander chooses goals inside each cached vertical habitat.
TEST_F(CrowdSimulationTest, WanderChoosesGoalsInsideEachCachedVerticalHabitat) {
    Populate(256);
    for (auto& agent : input) {
        agent.floor = 2;
        agent.ceiling = 2.5f;
        agent.position.y = 2.2f;
        agent.goal = agent.position;
    }
    ASSERT_TRUE(Step());
    for (const auto& agent : output) {
        EXPECT_GE(agent.goal.y, agent.floor + profiles[0].bodyRadius);
        EXPECT_LE(agent.goal.y, agent.ceiling - profiles[0].bodyRadius);
    }
}
/// @brief Threat bypasses far LOD and zero decision budget within one update.
TEST_F(CrowdSimulationTest, ThreatBypassesFarLodAndZeroDecisionBudgetWithinOneUpdate) {
    Populate(1);
    input[0].decisionIn = 10;
    input[0].desiredVelocity = {0, 0, 1};
    settings.maximumDecisions = 0;
    ai::CrowdThreat threat;
    threat.position = {1, 0, 0};
    ASSERT_TRUE(Step({&threat, 1}));
    EXPECT_EQ(stats.decisions, 0U);
    EXPECT_EQ(stats.threatReactions, 1U);
    EXPECT_LT(output[0].velocity.x, 0);
    EXPECT_EQ(output[0].mode, ai::CrowdMode::FLEE);
    EXPECT_NE(output[0].events & ai::CrowdEvents::THREAT_ENTERED, 0U);
    EXPECT_GT(output[0].decisionIn, 9);
}
/// @brief Threat exit is one shot and does not lose elapsed time.
TEST_F(CrowdSimulationTest, ThreatExitIsOneShotAndDoesNotLoseElapsedTime) {
    Populate(1);
    input[0].threatIn = 0.02f;
    input[0].decisionIn = 5;
    settings.maximumDecisions = 0;
    ASSERT_TRUE(Step());
    Advance();
    ASSERT_TRUE(Step());
    EXPECT_EQ(output[0].threatIn, 0);
    EXPECT_NE(output[0].events & ai::CrowdEvents::THREAT_LEFT, 0U);
    EXPECT_NEAR(output[0].decisionAge, 2.0f / 60, 1e-6f);
    Advance();
    ASSERT_TRUE(Step());
    EXPECT_EQ(output[0].events & ai::CrowdEvents::THREAT_LEFT, 0U);
}
/// @brief Near mid far intervals only reduce decisions.
TEST_F(CrowdSimulationTest, NearMidFarIntervalsOnlyReduceDecisions) {
    Populate(3);
    input[0].position = {};
    input[1].position = {40, 0, 0};
    input[2].position = {90, 0, 0};
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(output[0].decisionIn, settings.nearInterval);
    EXPECT_FLOAT_EQ(output[1].decisionIn, settings.midInterval);
    EXPECT_FLOAT_EQ(output[2].decisionIn, settings.farInterval);
    Advance();
    ASSERT_TRUE(Step());
    EXPECT_EQ(stats.decisions, 0U);
    for (const auto& a : output) EXPECT_GT(a.velocity.LengthSq(), 0);
}
/// @brief Bounded perception can sense another group without flocking with it.
TEST_F(CrowdSimulationTest, BoundedPerceptionCanSenseAnotherGroupWithoutFlockingWithIt) {
    Populate(3);
    input[0].senseGroup = 2;
    input[1].group = 1;
    input[2].group = 2;
    input[2].position = {0.5f, 0, 0};
    ASSERT_TRUE(Step());
    EXPECT_EQ(output[0].sensedIndex, 2);
    EXPECT_NEAR(output[0].sensedDistance, 0.5f, 1e-6f);
}
/// @brief External movement respects acceleration and turn rate.
TEST_F(CrowdSimulationTest, ExternalMovementRespectsAccelerationAndTurnRate) {
    Populate(1);
    input[0].intent = ai::CrowdIntent::EXTERNAL;
    input[0].velocity = {0, 0, 1};
    input[0].externalVelocity = {-1, 0, 0};
    ASSERT_TRUE(Step());
    EXPECT_LE((output[0].velocity - input[0].velocity).Length(), profiles[0].maximumAcceleration * settings.deltaSeconds + 1e-5f);
    EXPECT_LE(stats.maximumTurn, profiles[0].maximumTurnRate * settings.deltaSeconds + 0.001f);
}
/// @brief Opposite direction turn has deterministic tangent.
TEST_F(CrowdSimulationTest, OppositeDirectionTurnHasDeterministicTangent) {
    Populate(1);
    input[0].intent = ai::CrowdIntent::EXTERNAL;
    input[0].velocity = {0, 0, 1};
    input[0].externalVelocity = {0, 0, -1};
    ASSERT_TRUE(Step());
    EXPECT_GT(output[0].velocity.z, 0);
    EXPECT_GT(std::abs(output[0].velocity.x), 0);
}
/// @brief Safety uses body radius and cached floor ceiling every update.
TEST_F(CrowdSimulationTest, SafetyUsesBodyRadiusAndCachedFloorCeilingEveryUpdate) {
    Populate(1);
    input[0].floor = -0.5f;
    input[0].ceiling = 0.5f;
    input[0].position = {0, 0.49f, 0};
    input[0].decisionIn = 5;
    ASSERT_TRUE(Step());
    EXPECT_LE(output[0].position.y, 0.5f - profiles[0].bodyRadius);
    EXPECT_NE(output[0].events & ai::CrowdEvents::CONSTRAINED, 0U);
}
/// @brief Collapsed vertical envelope stops instead of producing nan.
TEST_F(CrowdSimulationTest, CollapsedVerticalEnvelopeStopsInsteadOfProducingNan) {
    Populate(1);
    input[0].floor = 0;
    input[0].ceiling = 0.1f;
    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(output[0].velocity.LengthSq(), 0);
    EXPECT_NE(output[0].events & ai::CrowdEvents::CONSTRAINED, 0U);
}
/// @brief Obstacle penetration projects outside body clearance.
TEST_F(CrowdSimulationTest, ObstaclePenetrationProjectsOutsideBodyClearance) {
    Populate(1);
    ai::CrowdObstacle obstacle;
    obstacle.radius = 0.5f;
    ASSERT_TRUE(Step({}, {&obstacle, 1}));
    EXPECT_GE((output[0].position - obstacle.position).Length(), 0.5f + profiles[0].bodyRadius - 1e-5f);
}
/// @brief Arrival does not instantly remove velocity beyond acceleration budget.
TEST_F(CrowdSimulationTest, ArrivalDoesNotInstantlyRemoveVelocityBeyondAccelerationBudget) {
    Populate(1);
    input[0].intent = ai::CrowdIntent::ARRIVE;
    input[0].goal = {0, 0, 0.21f};
    input[0].velocity = {0, 0, 1};
    ASSERT_TRUE(Step());
    EXPECT_LE((output[0].velocity - input[0].velocity).Length(), profiles[0].maximumAcceleration * settings.deltaSeconds + 1e-5f);
    EXPECT_NE(output[0].events & ai::CrowdEvents::ARRIVED, 0U);
}
/// @brief Checks identical seed snapshots replay exactly without input mutation.
TEST_F(CrowdSimulationTest, IdenticalSeedSnapshotsReplayExactlyWithoutInputMutation) {
    Populate(1000);
    auto replay = input;
    auto first = output;
    ai::CrowdWorkspace other;
    ai::CrowdStats otherStats;
    for (int step = 0; step < 60; ++step) {
        ASSERT_TRUE(Step());
        ASSERT_TRUE(ai::StepCrowd({settings, profiles, replay, {}, {}}, first, otherStats, other));
        for (std::size_t i = 0; i < input.size(); ++i) {
            EXPECT_FLOAT_EQ(output[i].position.x, first[i].position.x);
            EXPECT_FLOAT_EQ(output[i].position.y, first[i].position.y);
            EXPECT_FLOAT_EQ(output[i].position.z, first[i].position.z);
            EXPECT_EQ(output[i].seed, first[i].seed);
        }
        replay.swap(first);
        Advance();
    }
}
/// @brief Invalid or aliased inputs leave outputs and stats unchanged.
TEST_F(CrowdSimulationTest, InvalidOrAliasedInputsLeaveOutputsAndStatsUnchanged) {
    Populate(1);
    output[0].fear = 0.7f;
    stats.decisions = 123;
    input[0].velocity.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(Step());
    EXPECT_FLOAT_EQ(output[0].fear, 0.7f);
    EXPECT_EQ(stats.decisions, 123U);
    input[0].velocity = {};
    EXPECT_FALSE(ai::StepCrowd({settings, profiles, input, {}, {}}, input, stats, workspace));
}
/// @brief Inactive slots retain state and emit no repeated events.
TEST_F(CrowdSimulationTest, InactiveSlotsRetainStateAndEmitNoRepeatedEvents) {
    Populate(1);
    input[0].flags = 0;
    input[0].events = 63;
    input[0].position = {1, 2, 3};
    ASSERT_TRUE(Step());
    EXPECT_EQ(output[0].events, 0U);
    EXPECT_FLOAT_EQ(output[0].position.x, 1);
    EXPECT_EQ(stats.decisions, 0U);
}
/// @brief Spatial threats retain input order strength ties and intermediate memory.
TEST_F(CrowdSimulationTest, SpatialThreatsRetainInputOrderStrengthTiesAndIntermediateMemory) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    std::vector<ai::CrowdThreat> threats(64);
    for (auto& threat : threats) threat.position = {90, 90, 90};
    threats[3] = {{-1, 0, 0}, 1, 0.4f, 20, UINT32_MAX};
    threats[42] = {{1, 0, 0}, 1, 0.8f, 1, UINT32_MAX};
    threats[63] = {{0, 0, 1}, 1, 0.8f, 100, UINT32_MAX};
    threats[33] = {{0, 0, 0}, 1, 1, 100, 7};

    ASSERT_TRUE(Step(threats));

    EXPECT_VEC3_NEAR(output[0].dangerPosition, (math::Vector3{1, 0, 0}), 1e-6f);
    EXPECT_FLOAT_EQ(output[0].fear, 0.8f);
    EXPECT_FLOAT_EQ(output[0].threatIn, 20);
    EXPECT_EQ(stats.threatReactions, 1U);
    EXPECT_EQ(stats.decisions, 0U);
}
/// @brief Spatial threats use exact sphere boundary and zero radius.
TEST_F(CrowdSimulationTest, SpatialThreatsUseExactSphereBoundaryAndZeroRadius) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    std::vector<ai::CrowdThreat> threats(16);
    for (auto& threat : threats) threat.position = {90, 90, 90};
    threats[0] = {{1, 1, 1}, 1.5f, 1, 1, UINT32_MAX};
    threats[15] = {{0, -2, 0}, 2, 0.5f, 1, UINT32_MAX};

    ASSERT_TRUE(Step(threats));
    EXPECT_FLOAT_EQ(output[0].fear, 0.5f);
    EXPECT_VEC3_NEAR(output[0].dangerPosition, (math::Vector3{0, -2, 0}), 1e-6f);
    threats[15].position = {};
    threats[15].radius = 0;
    ASSERT_TRUE(Step(threats));
    EXPECT_FLOAT_EQ(output[0].fear, 0.5f);
}
/// @brief Spatial bounds retain rounded large radius threats.
TEST_F(CrowdSimulationTest, SpatialBoundsRetainRoundedLargeRadiusThreats) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    input[0].position = {9.98f, 0, 0};
    std::vector<ai::CrowdThreat> threats(16);
    for (auto& threat : threats) threat.position = {90, 90, 90};
    threats[15] = {{1000000, 0, 0}, 999990, 1, 1, UINT32_MAX};

    ASSERT_TRUE(Step(threats));

    EXPECT_FLOAT_EQ(output[0].fear, 1);
    EXPECT_EQ(stats.threatReactions, 1U);
}
/// @brief Spatial avoidance uses lookahead padding and strict sphere distance.
TEST_F(CrowdSimulationTest, SpatialAvoidanceUsesLookaheadPaddingAndStrictSphereDistance) {
    Populate(1);
    settings.deltaSeconds = 0.1f;
    settings.maximumDecisions = 0;
    settings.avoidanceLookahead = 4;
    input[0].velocity = {0, 0, 1};
    input[0].intent = ai::CrowdIntent::EXTERNAL;
    profiles[0].bodyRadius = 0.25f;
    profiles[0].separationRadius = 0.5f;
    profiles[0].cruiseSpeed = 10;
    profiles[0].maximumAcceleration = 1000;
    profiles[0].maximumTurnRate = 1000;
    std::vector<ai::CrowdObstacle> obstacles(16);
    for (auto& obstacle : obstacles) obstacle.position = {90, 90, 90};
    obstacles[0] = {{0.9f, 0.9f, 4.9f}, 0.25f};
    obstacles[12] = {{0.875f, 0, 4}, 0.25f};

    ASSERT_TRUE(Step({}, obstacles));
    EXPECT_VEC3_NEAR(output[0].velocity, (math::Vector3{-10, 0, 0}), 1e-5f);
    EXPECT_VEC3_NEAR(output[0].position, (math::Vector3{-1, 0, 0}), 1e-5f);
    obstacles[12].position.x = 1;
    ASSERT_TRUE(Step({}, obstacles));
    EXPECT_VEC3_NEAR(output[0].velocity, (math::Vector3{}), 1e-6f);
}
/// @brief Checks projection requeries later spheres without revisiting earlier indices.
TEST_F(CrowdSimulationTest, ProjectionRequeriesLaterSpheresWithoutRevisitingEarlierIndices) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    profiles[0].bodyRadius = 0.25f;
    input[0].velocity = {1, 0, 0};
    std::vector<ai::CrowdObstacle> obstacles(16);
    for (auto& obstacle : obstacles) obstacle.position = {90, 90, 90};
    obstacles[0] = {{0, 0, 0}, 1};
    obstacles[1] = {{1.75f, 0, 0}, 1};

    ASSERT_TRUE(Step({}, obstacles));

    EXPECT_VEC3_NEAR(output[0].position, (math::Vector3{0.5f, 0, 0}), 1e-6f);
    EXPECT_EQ(stats.constraints, 1U);
}
/// @brief Long projection cascade retains the single forward pass.
TEST_F(CrowdSimulationTest, LongProjectionCascadeRetainsTheSingleForwardPass) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    profiles[0].bodyRadius = 0.25f;
    input[0].velocity = {1, 0, 0};
    std::vector<ai::CrowdObstacle> obstacles(32);
    for (auto& obstacle : obstacles) obstacle.position = {90, 90, 90};
    const float centers[] = {0, 1.5f, 0.5f, 2, 1, 2.5f};
    for (std::size_t index = 0; index < 6; ++index) obstacles[index] = {{centers[index], 0, 0}, 0.75f};

    ASSERT_TRUE(Step({}, obstacles));

    EXPECT_VEC3_NEAR(output[0].position, (math::Vector3{1.5f, 0, 0}), 1e-6f);
}
/// @brief Maximum dense inputs preserve exact projection and threat reaction.
TEST_F(CrowdSimulationTest, MaximumDenseInputsPreserveExactProjectionAndThreatReaction) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    profiles[0].bodyRadius = 0.25f;
    input[0].velocity = {1, 0, 0};
    std::vector<ai::CrowdThreat> threats(64);
    std::vector<ai::CrowdObstacle> obstacles(256);

    ASSERT_TRUE(Step(threats, obstacles));

    EXPECT_VEC3_NEAR(output[0].position, (math::Vector3{1.25f, 0, 0}), 1e-6f);
    EXPECT_FLOAT_EQ(output[0].fear, 1);
    EXPECT_EQ(stats.threatReactions, 1U);
    EXPECT_EQ(stats.constraints, 1U);
}
/// @brief Oversized lookahead and padding retain safe linear fallback.
TEST_F(CrowdSimulationTest, OversizedLookaheadAndPaddingRetainSafeLinearFallback) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    settings.avoidanceLookahead = 1000000;
    input[0].velocity = {1000000, 0, 0};
    std::vector<ai::CrowdObstacle> obstacles(16);
    for (auto& obstacle : obstacles) obstacle.position = {90, 90, 90};
    ASSERT_TRUE(Step({}, obstacles));
    EXPECT_VEC3_NEAR(output[0].position, (math::Vector3{}), 1e-6f);

    settings.minimum = {-1000000, -1000000, -1000000};
    settings.maximum = {1000000, 1000000, 1000000};
    input[0].floor = -1000000;
    input[0].ceiling = 1000000;
    input[0].velocity = {};
    profiles[0].bodyRadius = 999999;
    profiles[0].neighborRadius = profiles[0].separationRadius = 1000000;
    for (auto& obstacle : obstacles) { obstacle.position = {1000000, 1000000, 1000000}; obstacle.radius = 0; }
    obstacles[0] = {{500000, 0, 0}, 1000000};
    ASSERT_TRUE(Step({}, obstacles));
    EXPECT_VEC3_NEAR(output[0].position, (math::Vector3{-1, 0, 0}), 1e-6f);
}
/// @brief Reused spatial workspace drops old and shrunken sphere inputs.
TEST_F(CrowdSimulationTest, ReusedSpatialWorkspaceDropsOldAndShrunkenSphereInputs) {
    Populate(1);
    settings.deltaSeconds = 0;
    settings.maximumDecisions = 0;
    std::vector<ai::CrowdThreat> threats(64);
    std::vector<ai::CrowdObstacle> obstacles(256);
    ASSERT_TRUE(Step(threats, obstacles));
    EXPECT_EQ(stats.threatReactions, 1U);

    ASSERT_TRUE(Step());
    EXPECT_FLOAT_EQ(output[0].fear, 0);
    EXPECT_EQ(stats.constraints, 0U);
    EXPECT_VEC3_NEAR(output[0].position, (math::Vector3{}), 1e-6f);
    ai::CrowdObstacle distant{{90, 90, 90}, 0};
    ASSERT_TRUE(Step({}, {&distant, 1}));
    EXPECT_EQ(stats.constraints, 0U);
    output[0].fear = 0.7f;
    stats.decisions = 123;
    distant.radius = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(Step({}, {&distant, 1}));
    EXPECT_FLOAT_EQ(output[0].fear, 0.7f);
    EXPECT_EQ(stats.decisions, 123U);
}
}
