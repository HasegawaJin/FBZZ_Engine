/// @file    ParticleDrawLogicTests.cpp
/// @brief   パーティクル描画の GPU を使わない計算 (描画順・リボン頂点・重なり統計) を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawStats.hpp>
#include "Features/Geometry/Effects/ParticleDrawOrder.hpp"
#include "Features/Geometry/Effects/ParticleTrailRibbonBuilder.hpp"
#include <Math/LinearAlgebra/Vector3.hpp>
#include <array>
#include <vector>

namespace fbzz::tests {
namespace {

class ParticleDrawLogicTest : public testkit::Fixture {};

std::array<renderer::Particle, 3> MakeParticlesAtX(float x0, float x1, float x2)
{
    std::array<renderer::Particle, 3> particles{};
    particles[0].position = {x0, 0.f, 0.f};
    particles[1].position = {x1, 0.f, 0.f};
    particles[2].position = {x2, 0.f, 0.f};
    return particles;
}

TEST_F(ParticleDrawLogicTest, BackToFrontSelectsFarthestParticlesFirst)
{
    using namespace renderer;
    const auto particles = MakeParticlesAtX(1.f, 5.f, 3.f);
    ParticleOrderScratch scratch;

    const auto range = OrderParticlesForDraw(particles, 2u, ParticleSortMode::BackToFront, math::Vector3{}, scratch);

    // 予算を適用する前に全候補を遠い順へ並べるので、予算 2 なら最遠の 2 粒が残る。
    ASSERT_EQ(range.Size(), 2u);
    EXPECT_NEAR(range[0].position.x, 5.f, testkit::kTolerance);
    EXPECT_NEAR(range[1].position.x, 3.f, testkit::kTolerance);
}

TEST_F(ParticleDrawLogicTest, UnsortedModeKeepsInputOrderAndClampsBudget)
{
    using namespace renderer;
    const auto particles = MakeParticlesAtX(1.f, 5.f, 3.f);
    ParticleOrderScratch scratch;

    const auto range = OrderParticlesForDraw(particles, 10u, ParticleSortMode::None, math::Vector3{}, scratch);

    // 並べ替えない場合は添字列を使わず、粒子数へ切り詰めた入力順の範囲を返す。
    EXPECT_TRUE(range.order.empty());
    ASSERT_EQ(range.Size(), 3u);
    EXPECT_NEAR(range[0].position.x, 1.f, testkit::kTolerance);
    EXPECT_NEAR(range[2].position.x, 3.f, testkit::kTolerance);
}

TEST_F(ParticleDrawLogicTest, EmptyBudgetReturnsEmptyRange)
{
    using namespace renderer;
    const auto particles = MakeParticlesAtX(1.f, 5.f, 3.f);
    ParticleOrderScratch scratch;

    const auto range = OrderParticlesForDraw(particles, 0u, ParticleSortMode::BackToFront, math::Vector3{}, scratch);

    EXPECT_EQ(range.Size(), 0u);
}

TEST_F(ParticleDrawLogicTest, RibbonHasSixVerticesPerSegmentAndAgeFadesToTail)
{
    using namespace renderer;
    std::array<Particle, 1> particles{};
    particles[0].size = 1.f;
    particles[0].trailCount = 2;
    particles[0].trailPoints[0] = {0.f, 0.f, -1.f};
    particles[0].trailPoints[1] = {0.f, 0.f, -2.f};
    ParticleTrailSettings trail{};
    trail.trailPointCount = 2;
    ParticleTrailRibbonBuilder builder;

    const auto& vertices = builder.Build(ParticleDrawRange{particles, {}}, trail, math::Vector3{0.f, 5.f, 0.f});

    // 本体 + 履歴 2 点 = 3 点のポリライン = 2 線分 = 12 頂点。
    ASSERT_EQ(vertices.size(), 12u);
    // age は本体側が 1、尾の先端が 0。線分の始点 (topLeft) と終点 (topRight) で分かれる。
    EXPECT_NEAR(vertices[0].age, 1.f, testkit::kTolerance);
    EXPECT_NEAR(vertices[1].age, 0.5f, testkit::kTolerance);
    EXPECT_NEAR(vertices[7].age, 0.f, testkit::kTolerance);
    // 上下の頂点は帯の中心線を挟んで対称になる。
    const math::Vector3 center = (vertices[0].position + vertices[2].position) * 0.5f;
    EXPECT_NEAR(center.x, 0.f, testkit::kTolerance);
    EXPECT_NEAR(center.y, 0.f, testkit::kTolerance);
    EXPECT_NEAR(center.z, 0.f, testkit::kTolerance);
}

TEST_F(ParticleDrawLogicTest, RibbonSkipsParticlesWithoutHistory)
{
    using namespace renderer;
    std::array<Particle, 2> particles{};
    ParticleTrailSettings trail{};
    ParticleTrailRibbonBuilder builder;

    const auto& vertices = builder.Build(ParticleDrawRange{particles, {}}, trail, math::Vector3{0.f, 5.f, 0.f});

    EXPECT_TRUE(vertices.empty());
}

TEST_F(ParticleDrawLogicTest, RibbonParticleCountIsCapped)
{
    using namespace renderer;
    std::vector<Particle> particles(ParticleTrailRibbonBuilder::MAX_RIBBON_PARTICLES + 10);
    for (auto& particle : particles) {
        particle.trailCount = 1;
        particle.trailPoints[0] = {0.f, 0.f, -1.f};
    }
    ParticleTrailSettings trail{};
    trail.trailPointCount = 1;
    ParticleTrailRibbonBuilder builder;

    const auto& vertices = builder.Build(ParticleDrawRange{particles, {}}, trail, math::Vector3{0.f, 5.f, 0.f});

    // 上限を超えた粒子は尾を持たない。1 粒 1 線分 6 頂点。
    EXPECT_EQ(vertices.size(), static_cast<std::size_t>(ParticleTrailRibbonBuilder::MAX_RIBBON_PARTICLES) * 6u);
}

TEST_F(ParticleDrawLogicTest, OverdrawStatsSummarizeLayerCounts)
{
    using namespace renderer;
    // 2x2 画素の RGBA。R が重なり枚数: 0, 1, 2, 6。
    const std::vector<float> counts{
        0.f, 0.f, 0.f, 1.f,
        1.f, 0.f, 0.f, 1.f,
        2.f, 0.f, 0.f, 1.f,
        6.f, 0.f, 0.f, 1.f,
    };

    const auto stats = ComputeParticleOverdrawStats(counts, 2u, 2u, 42u);

    EXPECT_TRUE(stats.valid);
    EXPECT_EQ(stats.frame, 42u);
    EXPECT_NEAR(stats.coveredRatio, 0.75f, testkit::kTolerance);
    EXPECT_NEAR(stats.meanLayers, 3.f, testkit::kTolerance);
    EXPECT_NEAR(stats.maxLayers, 6.f, testkit::kTolerance);
    EXPECT_NEAR(stats.heavyRatio, 0.25f, testkit::kTolerance);
    EXPECT_NEAR(stats.overdrawFactor, 2.25f, testkit::kTolerance);
}

TEST_F(ParticleDrawLogicTest, OverdrawStatsRejectEmptyOrShortInput)
{
    using namespace renderer;
    const std::vector<float> shortCounts(4, 1.f);

    EXPECT_FALSE(ComputeParticleOverdrawStats({}, 0u, 0u, 1u).valid);
    EXPECT_FALSE(ComputeParticleOverdrawStats(shortCounts, 2u, 2u, 1u).valid);
}

} // namespace
} // namespace fbzz::tests
