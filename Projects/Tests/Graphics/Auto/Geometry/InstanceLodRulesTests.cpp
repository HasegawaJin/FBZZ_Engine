/// @file    InstanceLodRulesTests.cpp
/// @brief   配置物の LOD 選択規則 (影の投影サイズ・画面高・植生のセル内順位) と、境目で次の LOD を混ぜる割合を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/Features/Geometry/Instancing/InstanceLodRules.hpp"
#include "../../../../Graphics/src/Features/Geometry/Instancing/InstanceMaterialRules.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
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

/// @brief 境目の画面高の 1.5 倍から次の LOD を混ぜるビュー。描画距離の端では消さない。
InstanceView BlendingView()
{
    auto view = PerspectiveView();
    view.transition = {1.5f, 0.0f, 0.0f, 0.0f};
    return view;
}

/// @brief ビューから見た球の LOD 番号。
uint32_t LodOf(const InstanceView& view, const math::Vector4& sphere)
{
    return CpuLod(view, LodScreenHeight(view, sphere));
}

/// @brief 葉の揺れの強さ [m] と速さだけを持つ材質。
renderer::RenderMaterial Leaves(float strength, float frequency)
{
    renderer::RenderMaterial material;
    const float wind[]{strength, frequency};
    std::memcpy(material.gbufferParams.data() + 68, wind, sizeof(wind));
    return material;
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

/// @brief 葉が動く距離の上限は、LeafWind.hlsli の式の動きを必ず覆い、1 フレームほどの短い時間では大きすぎもしない。
TEST_F(InstanceLodRulesTest, LeafMotionLimitCoversTheWindFormula)
{
    constexpr double STRENGTH = 0.15;
    // 付け根から離れた葉の横の動き。位相は、置いた位置 (gustPhase) と葉の中の位置 (flutterPhase) で決まる。
    struct Offset {
        double x = 0.0; ///< x 方向のずれ [m]。
        double z = 0.0; ///< z 方向のずれ [m]。
    };
    const auto offsetAt = [](double time, double gustPhase, double flutterPhase) {
        const double gust = std::sin(time + gustPhase) * 0.65 + std::sin(time * 0.47 + gustPhase * 1.7) * 0.35;
        const double flutter = std::sin(time * 3.7 + flutterPhase) * 0.5;
        return Offset{STRENGTH * (gust + flutter), STRENGTH * (gust * 0.36 - flutter * 0.4)};
    };

    for (const float frequency : {0.4f, 1.0f, 3.0f}) {
        for (const float seconds : {1.0f / 120.0f, 1.0f / 60.0f, 0.1f, 5.0f}) {
            SCOPED_TRACE(frequency);
            SCOPED_TRACE(seconds);
            double longest = 0.0;
            for (int sample = 0; sample < 3200; ++sample) {
                const double phase = sample % 8;
                const double time = sample / 8 * 0.37;
                const Offset before = offsetAt(time * frequency, phase * 0.8, phase * 1.1);
                const Offset after = offsetAt((time + seconds) * frequency, phase * 0.8, phase * 1.1);
                longest = std::max(longest, std::hypot(after.x - before.x, after.z - before.z));
            }

            const auto leaves = Leaves(static_cast<float>(STRENGTH), frequency);
            const double limit = LeafMotionLimit(leaves, seconds);
            EXPECT_LE(longest, limit);
            if (seconds < 0.05f) {
                EXPECT_GT(longest, limit * 0.9);
            }
            // 時刻が戻っても (巻き戻しやループ)、動く距離は同じ。
            EXPECT_EQ(LeafMotionLimit(leaves, -seconds), LeafMotionLimit(leaves, seconds));
        }
    }
}

/// @brief 揺れない材質と、風の時刻が進まないフレームでは、葉は動かない。速さが 0 の材質は、シェーダーと同じ下限の速さで揺れる。
TEST_F(InstanceLodRulesTest, LeafMotionLimitIsZeroOnlyWhenNothingMoves)
{
    constexpr float FRAME = 1.0f / 60.0f;
    EXPECT_EQ(LeafMotionLimit(Leaves(0.0f, 1.0f), FRAME), 0.0f);
    EXPECT_EQ(LeafMotionLimit(Leaves(-0.1f, 1.0f), FRAME), 0.0f);
    EXPECT_EQ(LeafMotionLimit(Leaves(0.1f, 1.0f), 0.0f), 0.0f);
    EXPECT_GT(LeafMotionLimit(Leaves(0.1f, 0.0f), FRAME), 0.0f);
    EXPECT_FLOAT_EQ(LeafMotionLimit(Leaves(0.1f, 0.0f), FRAME), LeafMotionLimit(Leaves(0.1f, 0.01f), FRAME));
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
    EXPECT_EQ(LodOf(view, {0.0f, 0.0f, 3.0f, 1.0f}), 0u);
    EXPECT_EQ(LodOf(view, {0.0f, 0.0f, 10.0f, 1.0f}), 1u);
    EXPECT_EQ(LodOf(view, {0.0f, 0.0f, 30.0f, 1.0f}), 2u);
    EXPECT_EQ(LodOf(view, {0.0f, 0.0f, 100.0f, 1.0f}), 2u);
}

/// @brief 平行投影では距離に依らず、球の半径だけで LOD が決まる。
TEST_F(InstanceLodRulesTest, CpuLodIgnoresDistanceForOrthographicViews)
{
    auto view = PerspectiveView();
    view.metrics.w = 1.0f;
    EXPECT_EQ(LodOf(view, {0.0f, 0.0f, 5.0f, 0.3f}), 0u);
    EXPECT_EQ(LodOf(view, {0.0f, 0.0f, 500.0f, 0.3f}), 0u);
    EXPECT_EQ(LodOf(view, {0.0f, 0.0f, 5.0f, 0.12f}), 1u);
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

/// @brief 影の LOD の下限は、選ばれた LOD を細かくせず、最後の LOD も超えない。
TEST_F(InstanceLodRulesTest, FinestAllowedLodOnlyCoarsensTheSelection)
{
    auto view = PerspectiveView();
    view.transition.w = 1.0f;
    EXPECT_EQ(VegetationLod(view, 0u, 0u, 0u), 1u);
    EXPECT_EQ(VegetationLod(view, 2u, 0u, 0u), 2u);
    view.transition.w = 9.0f;
    EXPECT_EQ(VegetationLod(view, 0u, 0u, 0u), 2u);
}

/// @brief 混ぜるのは境目の手前だけで、境目に近づくほど選んだ LOD の画素が減り、境目でちょうど無くなる。
TEST_F(InstanceLodRulesTest, NextLodIsMixedInJustBeforeTheSwitch)
{
    const auto view = BlendingView();

    // 境目の画面高は 0.5。0.75 より大きく映る間は、選んだ LOD だけを描く。
    for (const float height : {2.0f, 0.75f}) {
        SCOPED_TRACE(height);
        const auto transition = SelectLodTransition(view, 0u, height, 0.0f);
        EXPECT_EQ(transition.coverage, INSTANCE_FULL_COVERAGE);
        EXPECT_FALSE(transition.blendsNext);
    }

    uint32_t previous = INSTANCE_FULL_COVERAGE;
    for (const float height : {0.7f, 0.625f, 0.55f, 0.51f}) {
        SCOPED_TRACE(height);
        const auto transition = SelectLodTransition(view, 0u, height, 0.0f);
        EXPECT_TRUE(transition.blendsNext);
        EXPECT_GT(transition.coverage, 0u);
        EXPECT_LT(transition.coverage, previous);
        previous = transition.coverage;
    }

    // 混ぜる範囲の中央では、半分ずつ描く。
    EXPECT_EQ(SelectLodTransition(view, 0u, 0.625f, 0.0f).coverage, (INSTANCE_FULL_COVERAGE + 1u) / 2u);

    // 境目では次の LOD だけになる。LOD 番号が変わった直後も同じ絵なので、切り替わる瞬間は無い。
    const auto boundary = SelectLodTransition(view, 0u, 0.5f, 0.0f);
    EXPECT_EQ(boundary.coverage, 0u);
    EXPECT_TRUE(boundary.blendsNext);
    const auto after = SelectLodTransition(view, 1u, 0.499f, 0.0f);
    EXPECT_EQ(after.coverage, INSTANCE_FULL_COVERAGE);
    EXPECT_FALSE(after.blendsNext);
}

/// @brief 境目の間隔が混ぜる範囲より狭いときは、もう 1 つ手前の境目から混ぜ始める。前の切り替えと重ならず、割合も跳ばない。
TEST_F(InstanceLodRulesTest, MixingStartsAtThePreviousBoundaryWhenLodsAreClose)
{
    auto view = BlendingView();
    view.heights = {0.25f, 0.2f, 0.05f, 0.0f};

    // 倍率だけで決めると 0.3 から混ぜ始め、LOD 1 に変わる 0.25 で既に半分ほど混ざっている。
    const auto atPreviousBoundary = SelectLodTransition(view, 1u, 0.25f, 0.0f);
    EXPECT_EQ(atPreviousBoundary.coverage, INSTANCE_FULL_COVERAGE);
    EXPECT_FALSE(atPreviousBoundary.blendsNext);
    EXPECT_NEAR(static_cast<float>(SelectLodTransition(view, 1u, 0.225f, 0.0f).coverage), 0.5f * static_cast<float>(INSTANCE_FULL_COVERAGE), 1.0f);
}

/// @brief 混ぜない設定と、次の LOD が無い最後の LOD では、境目の近くでも全画素を描く。
TEST_F(InstanceLodRulesTest, DisabledMixingAndTheLastLodDrawEveryPixel)
{
    auto disabled = PerspectiveView();
    disabled.transition.x = 1.0f;
    const auto blending = BlendingView();

    for (const auto& transition : {SelectLodTransition(disabled, 0u, 0.51f, 0.0f), SelectLodTransition(InstanceView{}, 0u, 0.51f, 0.0f),
             SelectLodTransition(blending, 2u, 0.06f, 0.0f)}) {
        EXPECT_EQ(transition.coverage, INSTANCE_FULL_COVERAGE);
        EXPECT_FALSE(transition.blendsNext);
    }
}

/// @brief 描画距離の端では、次の LOD で埋めずに画素を減らし、端でちょうど無くなる。境目の近くでも、端の規則が優先する。
TEST_F(InstanceLodRulesTest, DrawDistanceEdgeFadesOutWithoutAnotherLod)
{
    auto view = BlendingView();
    view.transition.y = 80.0f;
    view.transition.z = 100.0f;
    constexpr float NEAR_BOUNDARY = 0.625f;

    const auto beforeFade = SelectLodTransition(view, 0u, NEAR_BOUNDARY, 80.0f);
    EXPECT_TRUE(beforeFade.blendsNext);

    const auto halfway = SelectLodTransition(view, 0u, NEAR_BOUNDARY, 90.0f);
    EXPECT_EQ(halfway.coverage, INSTANCE_FULL_COVERAGE - (INSTANCE_FULL_COVERAGE + 1u) / 2u);
    EXPECT_FALSE(halfway.blendsNext);

    const auto edge = SelectLodTransition(view, 0u, NEAR_BOUNDARY, 100.0f);
    EXPECT_EQ(edge.coverage, 0u);
    EXPECT_FALSE(edge.blendsNext);
}

/// @brief 可視 ID は、最大の配置スロットでも画素の残し方と混ざらない。割合を持たない ID は、全画素を描く値になる。
TEST_F(InstanceLodRulesTest, PackedVisibleInstanceKeepsSlotAndFadeApart)
{
    for (const uint32_t slot : {0u, 1u, INSTANCE_SLOT_MASK}) {
        SCOPED_TRACE(slot);
        EXPECT_EQ(VisibleInstanceSlot(slot), slot);
        EXPECT_FLOAT_EQ(VisibleInstanceFade(slot), 0.0f);
        for (const uint32_t coverage : {1u, 1024u, INSTANCE_FULL_COVERAGE}) {
            SCOPED_TRACE(coverage);
            const float expected = static_cast<float>(coverage) / static_cast<float>(INSTANCE_FULL_COVERAGE);
            const uint32_t detailed = PackVisibleInstance(slot, coverage, false);
            const uint32_t coarse = PackVisibleInstance(slot, coverage, true);
            EXPECT_EQ(VisibleInstanceSlot(detailed), slot);
            EXPECT_EQ(VisibleInstanceSlot(coarse), slot);
            EXPECT_FLOAT_EQ(VisibleInstanceFade(detailed), expected);
            EXPECT_FLOAT_EQ(VisibleInstanceFade(coarse), -expected);
        }
    }
}

} // namespace
} // namespace fbzz::tests
