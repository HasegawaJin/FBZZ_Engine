/// @file    InstanceLodRulesTests.cpp
/// @brief   配置物の LOD 選択規則 (影の投影サイズ・画面高・植生のセル内順位) を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/Features/Geometry/Instancing/InstanceLodRules.hpp"
#include <cmath>
#include <cstdint>
#include <limits>

namespace fbzz::tests {
namespace {
using namespace renderer::instancing;

class InstanceLodRulesTest : public testkit::Fixture {};

/// @brief LOD 3 枚、画面高の閾値 0.5 / 0.2 / 0.05 の透視投影ビューを作る。カメラは原点、ビュー高さと射影倍率は 1000 px。
InstanceView PerspectiveView()
{
    InstanceView view{};
    view.cameraProjection = {0.0f, 0.0f, 0.0f, 1000.0f};
    view.metrics = {1000.0f, 0.1f, 0.0f, 0.0f};
    view.heights = {0.5f, 0.2f, 0.05f, 0.0f};
    view.counts = {0u, 3u, 0u, 0u};
    return view;
}

/// @brief 影の投影サイズが小さいほど粗い LOD になり、小さすぎれば影を描かない。
TEST_F(InstanceLodRulesTest, ShadowCasterMinimumLodCoarsensWithProjectedSize)
{
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {0.0f, 0.0f, 0.0f, 0.25f}), SHADOW_CASTER_CULLED);
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {0.0f, 0.0f, 0.0f, 1.0f}), 3u);
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {0.0f, 0.0f, 0.0f, 5.0f}), 2u);
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {0.0f, 0.0f, 0.0f, 15.0f}), 1u);
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {0.0f, 0.0f, 0.0f, 30.0f}), 0u);
}

/// @brief 倍率が 0 以下、または球が有限でないときは、影の LOD を制限しない。
TEST_F(InstanceLodRulesTest, ShadowCasterMinimumLodDoesNotLimitInvalidInputs)
{
    const float infinity = std::numeric_limits<float>::infinity();
    EXPECT_EQ(ShadowCasterMinimumLod(0.0f, {0.0f, 0.0f, 0.0f, 0.25f}), 0u);
    EXPECT_EQ(ShadowCasterMinimumLod(-1.0f, {0.0f, 0.0f, 0.0f, 0.25f}), 0u);
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {0.0f, 0.0f, 0.0f, 0.0f}), 0u);
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {0.0f, 0.0f, 0.0f, infinity}), 0u);
    EXPECT_EQ(ShadowCasterMinimumLod(1.0f, {std::nanf(""), 0.0f, 0.0f, 1.0f}), 0u);
}

/// @brief 透視投影では、遠いほど画面高が小さくなり粗い LOD を選ぶ。閾値に届かなければ最後の LOD。
TEST_F(InstanceLodRulesTest, CpuLodFollowsScreenHeightThresholds)
{
    const auto view = PerspectiveView();
    EXPECT_EQ(CpuLod(view, {0.0f, 0.0f, 3.0f, 1.0f}), 0u);
    EXPECT_EQ(CpuLod(view, {0.0f, 0.0f, 10.0f, 1.0f}), 1u);
    EXPECT_EQ(CpuLod(view, {0.0f, 0.0f, 30.0f, 1.0f}), 2u);
    EXPECT_EQ(CpuLod(view, {0.0f, 0.0f, 100.0f, 1.0f}), 2u);
}

/// @brief 平行投影では距離に依らず、球の半径だけで LOD が決まる。
TEST_F(InstanceLodRulesTest, CpuLodIgnoresDistanceForOrthographicViews)
{
    auto view = PerspectiveView();
    view.metrics.w = 1.0f;
    EXPECT_EQ(CpuLod(view, {0.0f, 0.0f, 5.0f, 0.3f}), 0u);
    EXPECT_EQ(CpuLod(view, {0.0f, 0.0f, 500.0f, 0.3f}), 0u);
    EXPECT_EQ(CpuLod(view, {0.0f, 0.0f, 5.0f, 0.12f}), 1u);
}

/// @brief セル内の順位が上限以上の個体は、順位に応じた LOD まで粗くされる。
TEST_F(InstanceLodRulesTest, VegetationLodAppliesPerCellRankLimits)
{
    auto view = PerspectiveView();
    view.counts[1] = 4u;
    view.vegetation = {2u, 1u, 0u, 0u};
    EXPECT_EQ(VegetationLod(view, 0u, 0u, 0u), 0u);
    EXPECT_EQ(VegetationLod(view, 0u, 1u, 0u), 1u);
    EXPECT_EQ(VegetationLod(view, 0u, 2u, 0u), 2u);
    EXPECT_EQ(VegetationLod(view, 3u, 2u, 0u), 3u);
}

/// @brief 影の詳細度上限と最小 LOD は、最後の LOD を超えず、選ばれた LOD より細かくしない。
TEST_F(InstanceLodRulesTest, VegetationLodClampsToTheLastLodAndHonorsTheShadowLimit)
{
    auto view = PerspectiveView();
    view.counts[1] = 2u;
    view.vegetation = {0u, 0u, 1u, 0u};
    EXPECT_EQ(VegetationLod(view, 0u, 0u, 0u), 0u);
    EXPECT_EQ(VegetationLod(view, 0u, 1u, 0u), 1u);
    EXPECT_EQ(VegetationLod(view, 0u, 0u, 4u), 1u);
}

} // namespace
} // namespace fbzz::tests
