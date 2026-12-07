/// @file    ResourceEpochTests.cpp
/// @brief   ResourceEpoch が同じ Manager の同じ世代でだけ一致することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Renderer/Resources/ResourceEpoch.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>

namespace fbzz::tests {
namespace {
class ResourceEpochTest : public testkit::Fixture {
protected:
    testkit::ResourceTrackingRenderer m_device; ///< GPU を持たない資源の数え役。
};
} // namespace

/// @brief 同じ Manager の同じ世代では、印が一致し IsCurrent が真になる。
TEST_F(ResourceEpochTest, SameManagerAndGenerationMatches)
{
    renderer::ResourceManager resources(m_device);
    const renderer::ResourceEpoch first = resources.Lifetime().CurrentEpoch();
    const renderer::ResourceEpoch second = resources.Lifetime().CurrentEpoch();

    EXPECT_TRUE(first.IsValid());
    EXPECT_TRUE(first == second);
    EXPECT_TRUE(first.IsCurrent(resources));
    EXPECT_EQ(first.GetInstanceId(), resources.GetInstanceId());
}

/// @brief Reset の後は、Reset 前の印が現在の世代と一致しない。
TEST_F(ResourceEpochTest, ResetInvalidatesEarlierEpoch)
{
    renderer::ResourceManager resources(m_device);
    const renderer::ResourceEpoch before = resources.Lifetime().CurrentEpoch();

    resources.Lifetime().Reset();

    const renderer::ResourceEpoch after = resources.Lifetime().CurrentEpoch();
    EXPECT_FALSE(before.IsCurrent(resources));
    EXPECT_TRUE(before != after);
    EXPECT_TRUE(after.IsCurrent(resources));
    EXPECT_EQ(after.GetGeneration(), before.GetGeneration() + 1);
    EXPECT_EQ(after.GetInstanceId(), before.GetInstanceId());
}

/// @brief 別の Manager は同じ世代番号でも一致しない。
TEST_F(ResourceEpochTest, DifferentManagerDoesNotMatchEvenAtTheSameGeneration)
{
    renderer::ResourceManager first(m_device);
    renderer::ResourceManager second(m_device);
    ASSERT_EQ(first.Lifetime().CurrentEpoch().GetGeneration(), second.Lifetime().CurrentEpoch().GetGeneration());

    const renderer::ResourceEpoch firstEpoch = first.Lifetime().CurrentEpoch();

    EXPECT_FALSE(firstEpoch.IsCurrent(second));
    EXPECT_TRUE(firstEpoch != second.Lifetime().CurrentEpoch());
}

/// @brief 既定の印は無印で、どの Manager にも一致しない。
TEST_F(ResourceEpochTest, DefaultEpochMatchesNoManager)
{
    renderer::ResourceManager resources(m_device);
    const renderer::ResourceEpoch none;

    EXPECT_FALSE(none.IsValid());
    EXPECT_FALSE(none.IsCurrent(resources));
    EXPECT_TRUE(none == renderer::ResourceEpoch{});
}
} // namespace fbzz::tests
