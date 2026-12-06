/// @file    VolumeFlipbookAnalyticTests.cpp
/// @brief   解析ボリュームの puff 配置・詰め込み・ソース登録の契約を固定する。
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Asset/Flipbook/Volume/VolumeFlipbookAnalytic.hpp>
#include <Engine/Asset/Flipbook/Volume/VolumeFlipbookSources.hpp>

#include <cmath>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

class VolumeFlipbookAnalyticTest : public testkit::EngineFixture {};

constexpr float kFrameDt = 1.0f / 24.0f;

asset::VolumeFillFrame Pack(const std::vector<asset::VolumePuff>& puffs, float time)
{
    asset::VolumeFillFrame frame;
    asset::PackVolumeFill(puffs, asset::VolumeNoiseSettings{}, 64, time, kFrameDt, frame);
    return frame;
}

/// 重力・減速・進行方向への伸び・回転・膨張を全部持つ puff。
asset::VolumePuff BallisticPuff()
{
    asset::VolumePuff puff;
    puff.startCenter = { -0.3f, -0.2f, 0.0f };
    puff.velocity = { 0.8f, 1.2f, 0.1f };
    puff.acceleration = { 0.0f, -2.5f, 0.0f };
    puff.drag = 0.6f;
    puff.angularVelocity = { 0.5f, 1.5f, 0.2f };
    puff.expansionRate = 0.3f;
    puff.radius = 0.25f;
    puff.stretch = 1.2f;
    puff.stretchPerSpeed = 0.6f;
    puff.density = 1.5f;
    return puff;
}

} // namespace

/// @brief Center velocity is the derivative of the center.
TEST_F(VolumeFlipbookAnalyticTest, CenterVelocityIsTheDerivativeOfTheCenter)
{
    asset::VolumePuff withDrag = BallisticPuff();
    asset::VolumePuff withoutDrag = BallisticPuff();
    withoutDrag.drag = 0.0f;
    constexpr float kH = 1.0e-3f;

    for (const float age : { 0.1f, 0.5f, 1.2f }) {
        for (const asset::VolumePuff& puff : { withDrag, withoutDrag }) {
            const math::Vector3 numeric =
                (asset::PuffCenterAt(puff, age + kH) - asset::PuffCenterAt(puff, age - kH)) / (2.0f * kH);
            EXPECT_VEC3_NEAR(asset::PuffCenterVelocityAt(puff, age), numeric, testkit::kLooseTolerance);
        }
    }
    // 減速なしは放物線そのもの。
    const math::Vector3 parabola = withoutDrag.startCenter + withoutDrag.velocity * 0.5f
        + withoutDrag.acceleration * (0.5f * 0.25f);
    EXPECT_VEC3_NEAR(asset::PuffCenterAt(withoutDrag, 0.5f), parabola, testkit::kTolerance);
}

/// @brief Plume always has puffs to draw.
TEST_F(VolumeFlipbookAnalyticTest, PlumeAlwaysHasPuffsToDraw)
{
    asset::VolumeSourceSettings source;
    source.preset = "RisingPlume";
    source.frameCount = 64;
    source.frameDt = kFrameDt;
    const std::vector<asset::VolumePuff> puffs = asset::BuildVolumePuffs(source);
    const float start = asset::ResolveVolumeStartTime(source);

    for (int frame = 0; frame < source.frameCount; ++frame) {
        asset::VolumeFillFrame packed;
        EXPECT_GT(asset::PackVolumeFill(puffs, asset::VolumeNoiseSettings{}, 64,
                                        start + static_cast<float>(frame) * kFrameDt, kFrameDt, packed),
                  0u)
            << "frame=" << frame;
    }
}

/// @brief Checks every builtin source fits in the puff buffer.
TEST_F(VolumeFlipbookAnalyticTest, EveryBuiltinSourceFitsInThePuffBuffer)
{
    for (const asset::VolumeSourceDesc& desc : asset::VolumeSources()) {
        asset::VolumeSourceSettings source;
        source.preset = desc.name;
        source.frameCount = 64;
        source.frameDt = kFrameDt;
        const std::vector<asset::VolumePuff> puffs = asset::BuildVolumePuffs(source);
        const float start = asset::ResolveVolumeStartTime(source);
        EXPECT_FALSE(puffs.empty()) << desc.name;

        for (int frame = 0; frame < source.frameCount; ++frame) {
            const float time = start + static_cast<float>(frame) * kFrameDt;
            EXPECT_LE(asset::CountLiveVolumePuffs(puffs, time), asset::kVolumeFillMaxPuffs)
                << desc.name << " frame=" << frame;
        }
    }
}

/// @brief Pack drops puffs beyond the buffer capacity.
TEST_F(VolumeFlipbookAnalyticTest, PackDropsPuffsBeyondTheBufferCapacity)
{
    std::vector<asset::VolumePuff> puffs(asset::kVolumeFillMaxPuffs + 10);

    asset::VolumeFillFrame frame;
    const std::uint32_t packed = asset::PackVolumeFill(puffs, asset::VolumeNoiseSettings{}, 64, 0.0f, kFrameDt, frame);

    EXPECT_EQ(packed, asset::kVolumeFillMaxPuffs);
    EXPECT_EQ(frame.puffs.size(), static_cast<std::size_t>(asset::kVolumeFillMaxPuffs));
    EXPECT_EQ(frame.header.puffCount, asset::kVolumeFillMaxPuffs);
}

/// @brief Registered source is built and replaced by name.
TEST_F(VolumeFlipbookAnalyticTest, RegisteredSourceIsBuiltAndReplacedByName)
{
    const auto makeSource = [](std::size_t count) {
        asset::VolumeSourceDesc desc;
        desc.name = "Test.Custom";
        desc.build = [count](const asset::VolumeSourceSettings&, const asset::VolumeSourceRange& range) {
            std::vector<asset::VolumePuff> puffs(count);
            for (asset::VolumePuff& puff : puffs) puff.birthTime = range.start;
            return puffs;
        };
        return desc;
    };
    asset::VolumeSourceSettings source;
    source.preset = "Test.Custom";

    asset::RegisterVolumeSource(makeSource(2));
    EXPECT_EQ(asset::BuildVolumePuffs(source).size(), 2u);
    asset::RegisterVolumeSource(makeSource(3));
    EXPECT_EQ(asset::BuildVolumePuffs(source).size(), 3u);

    int sameName = 0;
    for (const asset::VolumeSourceDesc& desc : asset::VolumeSources())
        if (desc.name == "Test.Custom") ++sameName;
    EXPECT_EQ(sameName, 1);
}

/// @brief Unknown source builds nothing.
TEST_F(VolumeFlipbookAnalyticTest, UnknownSourceBuildsNothing)
{
    asset::VolumeSourceSettings source;
    source.preset = "NoSuchSource";

    EXPECT_TRUE(asset::BuildVolumePuffs(source).empty());
    EXPECT_FALSE(asset::VolumeSourceCanLoop(source));
}

/// @brief Builtin sources are registered.
TEST_F(VolumeFlipbookAnalyticTest, BuiltinSourcesAreRegistered)
{
    for (const char* name : { "Puff", "RisingPlume", "Fireball", "Torch", "Fountain", "WaterSplash",
                              "BloodSpray", "BloodBurst", asset::kVolumeEmitterSourceName }) {
        EXPECT_NE(asset::FindVolumeSource(name), nullptr) << name;
    }
}

/// @brief Emitter burst spawns count puffs at the start.
TEST_F(VolumeFlipbookAnalyticTest, EmitterBurstSpawnsCountPuffsAtTheStart)
{
    asset::VolumeSourceSettings source;
    source.preset = asset::kVolumeEmitterSourceName;
    source.emitter.burst = true;
    source.emitter.count = 10;

    const std::vector<asset::VolumePuff> puffs = asset::BuildVolumePuffs(source);

    ASSERT_EQ(puffs.size(), 10u);
    for (const asset::VolumePuff& puff : puffs) EXPECT_EQ(puff.birthTime, asset::ResolveVolumeStartTime(source));
    EXPECT_FALSE(asset::VolumeSourceCanLoop(source));
}

/// @brief Random cone stays inside its angle.
TEST_F(VolumeFlipbookAnalyticTest, RandomConeStaysInsideItsAngle)
{
    const math::Vector3 axis = math::Vector3{ 1.0f, 0.35f, 0.0f }.NormalizedOr(math::Vector3::RIGHT);
    const float halfAngle = 0.35f;
    for (std::uint32_t i = 0; i < 64; ++i) {
        const math::Vector3 direction = asset::VolumeRandomInCone(axis, halfAngle, 9, i, 0);
        EXPECT_NEAR(direction.Length(), 1.0f, testkit::kLooseTolerance);
        EXPECT_GE(math::Vector3::Dot(direction, axis), std::cos(halfAngle) - testkit::kLooseTolerance);
    }
}

/// @brief Density vanishes outside the cull radius.
TEST_F(VolumeFlipbookAnalyticTest, DensityVanishesOutsideTheCullRadius)
{
    asset::VolumeNoiseSettings noise;
    noise.amplitude = 1.0f;
    const math::Vector3 directions[] = {
        { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
        { 0.577f, 0.577f, 0.577f }, { -0.707f, 0.0f, 0.707f }, { 0.0f, -0.6f, 0.8f } };

    for (const float seed : { 0.0f, 13.0f, 71.5f }) {
        for (const math::Vector3& direction : directions) {
            const math::Vector3 y = direction * (asset::kVolumePuffBodyCullRadius + 0.001f);
            EXPECT_EQ(asset::EvaluatePuffBodyDensity(y, seed, noise), 0.0f) << "seed=" << seed;
        }
    }
}

} // namespace fbzz::tests
