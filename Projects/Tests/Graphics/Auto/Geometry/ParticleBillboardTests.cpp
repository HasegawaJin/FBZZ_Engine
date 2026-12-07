/// @file    ParticleBillboardTests.cpp
/// @brief   CPU 粒子の GPU 描画用レコードと従来頂点の同値性を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-03
#include <TestKit/TestKit.hpp>
#include <Graphics/Effects/Particles/ParticleBillboards.hpp>
#include <Graphics/Passes/Geometry/GeometryPasses.hpp>
#include <Graphics/Pipeline/Resources/Constants/ParticleConstantsCB.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <array>

namespace fbzz::tests {
namespace {

class ParticleBillboardTest : public testkit::Fixture {};

TEST_F(ParticleBillboardTest, PackedStreamPreservesDrawOrderAndFlipbook)
{
    using namespace renderer;
    std::array<Particle, 2> particles{};
    particles[0].position = {1.f, 2.f, 3.f};
    particles[1].position = {4.f, 5.f, 6.f};
    particles[1].velocity = {7.f, 8.f, 9.f};
    particles[1].color = {.18f, .38f, .58f, .78f};
    particles[1].size = .7f;
    particles[1].rotation = .4f;
    particles[1].uvRect = {.1f, .2f, .4f, .5f};
    particles[1].nextUvRect = {.4f, .5f, .7f, .8f};
    particles[1].spriteBlend = .35f;
    const std::array<std::size_t, 2> order{1, 0};
    const ParticleDrawRange drawRange{particles, order};
    const ParticleTrailSettings noTrail{};
    const math::Vector4 tint{1.f, 1.f, 1.f, 1.f};
    std::vector<ParticleVertex> legacy;
    std::vector<ParticleBillboardInstance> packed;

    ASSERT_EQ(BuildParticleBillboards(drawRange, noTrail, tint, legacy), 2);
    ASSERT_EQ(BuildParticleBillboardInstances(drawRange, noTrail, tint, packed), 2);
    ASSERT_EQ(packed.size(), 2u);
    ASSERT_EQ(legacy.size(), 8u);
    EXPECT_EQ(packed.size() * sizeof(packed.front()), 2u * PARTICLE_BILLBOARD_INSTANCE_BYTES);
    EXPECT_VEC3_NEAR(packed.front().center, particles[order.front()].position, testkit::kTolerance);
    for (std::size_t index = 0; index < packed.size(); ++index) {
        const auto& record = packed[index];
        const auto& vertex = legacy[index * 4];
        EXPECT_VEC3_NEAR(record.center, math::Vector3(vertex.center[0], vertex.center[1], vertex.center[2]), testkit::kTolerance);
        EXPECT_VEC3_NEAR(record.velocity, math::Vector3(vertex.velocity[0], vertex.velocity[1], vertex.velocity[2]), testkit::kTolerance);
        EXPECT_VEC4_NEAR(record.color, math::Vector4(vertex.color[0], vertex.color[1], vertex.color[2], vertex.color[3]), testkit::kTolerance);
        EXPECT_VEC4_NEAR(record.uvRect, math::Vector4(vertex.uvRect[0], vertex.uvRect[1], vertex.uvRect[2], vertex.uvRect[3]), testkit::kTolerance);
        EXPECT_VEC4_NEAR(record.nextUvRect,
            math::Vector4(vertex.nextUvRect[0], vertex.nextUvRect[1], vertex.nextUvRect[2], vertex.nextUvRect[3]), testkit::kTolerance);
        EXPECT_NEAR(record.size, vertex.size, testkit::kTolerance);
        EXPECT_NEAR(record.rotation, vertex.rotation, testkit::kTolerance);
        EXPECT_NEAR(record.spriteBlend, vertex.spriteBlend, testkit::kTolerance);
    }
}

TEST_F(ParticleBillboardTest, PackedTrailPreservesFadeAndOmitsRibbonSamples)
{
    using namespace renderer;
    std::array<Particle, 1> particles{};
    particles[0].position = {3.f, 2.f, 1.f};
    particles[0].size = 2.f;
    particles[0].color = {.9f, .8f, .7f, .6f};
    particles[0].trailCount = 2;
    particles[0].trailPoints[0] = {2.f, 2.f, 1.f};
    particles[0].trailPoints[1] = {1.f, 2.f, 1.f};
    const ParticleDrawRange drawRange{particles, {}};
    ParticleTrailSettings trail{};
    trail.trailEnabled = true;
    trail.trailPointCount = 2;
    const math::Vector4 tint{.5f, .6f, .7f, .8f};
    std::vector<ParticleVertex> legacy;
    std::vector<ParticleBillboardInstance> packed;

    ASSERT_EQ(BuildParticleBillboards(drawRange, trail, tint, legacy), 3);
    ASSERT_EQ(BuildParticleBillboardInstances(drawRange, trail, tint, packed), 3);
    EXPECT_NEAR(packed[1].center.x, 2.f, testkit::kTolerance);
    EXPECT_NEAR(packed[2].center.x, 1.f, testkit::kTolerance);
    EXPECT_NEAR(packed[2].size, legacy[8].size, testkit::kTolerance);
    EXPECT_NEAR(packed[2].color.w, legacy[8].color[3], testkit::kTolerance);
    trail.trailRibbon = true;
    EXPECT_EQ(BuildParticleBillboardInstances(drawRange, trail, tint, packed), 1);
    EXPECT_EQ(BuildParticleBillboardInstances({}, trail, tint, packed), 0);
    EXPECT_TRUE(packed.empty());
}

} // namespace
} // namespace fbzz::tests
