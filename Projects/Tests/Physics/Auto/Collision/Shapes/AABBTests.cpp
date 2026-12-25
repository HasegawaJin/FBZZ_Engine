/// @file    AABBTests.cpp
/// @brief   BroadPhase が使う AABB の重なり判定と合成の契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-02
///
/// Overlaps が «接している» をどちらに倒すかは、BVH の枝刈りと NarrowPhase へ渡す
/// 候補数を直接変える。境界を閉区間として扱う (接触も重なり) ことをここで固定する。
#include <TestKit/TestKit.hpp>

#include <Physics/Collision/Shapes/Collider.hpp>

namespace fbzz::tests {

namespace {

physics::AABB Box(const math::Vector3& center, float halfSize)
{
    const math::Vector3 extents(halfSize, halfSize, halfSize);
    return {center - extents, center + extents};
}

} // namespace

class AABBTest : public testkit::Fixture {};

/// @name 重なり判定

/// @brief Overlaps is `true` for boxes that share volume.
TEST_F(AABBTest, OverlapsIsTrueForBoxesThatShareVolume)
{
    EXPECT_TRUE(Box(math::Vector3::ZERO, 1.0f).Overlaps(Box(math::Vector3(1.0f, 0.0f, 0.0f), 1.0f)));
}

/// @brief Overlaps treats touching faces as overlapping.
TEST_F(AABBTest, OverlapsTreatsTouchingFacesAsOverlapping)
{
    // 境界は閉区間。ちょうど面が接している状態を «重なっている» 側に倒す。
    const physics::AABB a = Box(math::Vector3::ZERO, 1.0f);
    const physics::AABB b = Box(math::Vector3(2.0f, 0.0f, 0.0f), 1.0f);

    EXPECT_TRUE(a.Overlaps(b));
}

/// @brief Overlaps can be evaluated at compile time.
TEST_F(AABBTest, OverlapsCanBeEvaluatedAtCompileTime)
{
    // 判定の本体が DLL の中にあると、BVH の節ごとに関数呼び出しの重さが乗る。定数式で使えることを、本体がヘッダーにある証拠とする。
    constexpr physics::AABB box{math::Vector3(-1.0f, -1.0f, -1.0f), math::Vector3(1.0f, 1.0f, 1.0f)};
    constexpr physics::AABB touching{math::Vector3(1.0f, 1.0f, 1.0f), math::Vector3(2.0f, 2.0f, 2.0f)};
    constexpr physics::AABB apart{math::Vector3(1.1f, 1.0f, 1.0f), math::Vector3(2.0f, 2.0f, 2.0f)};

    static_assert(box.Overlaps(touching));
    static_assert(!box.Overlaps(apart));
}

/// @brief Overlaps is `false` when separated on the X axis.
TEST_F(AABBTest, OverlapsIsFalseWhenSeparatedOnTheXAxis)
{
    EXPECT_FALSE(Box(math::Vector3::ZERO, 1.0f).Overlaps(Box(math::Vector3(2.1f, 0.0f, 0.0f), 1.0f)));
}

/// @brief Overlaps is `false` when separated on the Y axis.
TEST_F(AABBTest, OverlapsIsFalseWhenSeparatedOnTheYAxis)
{
    EXPECT_FALSE(Box(math::Vector3::ZERO, 1.0f).Overlaps(Box(math::Vector3(0.0f, 2.1f, 0.0f), 1.0f)));
}

/// @brief Overlaps is `false` when separated on the Z axis.
TEST_F(AABBTest, OverlapsIsFalseWhenSeparatedOnTheZAxis)
{
    // 1 軸でも離れていれば非重なり。3 軸それぞれを別のテストにしているのは、
    // 判定式の軸を書き間違えたときに «どの軸か» がテスト名で分かるようにするため。
    EXPECT_FALSE(Box(math::Vector3::ZERO, 1.0f).Overlaps(Box(math::Vector3(0.0f, 0.0f, 2.1f), 1.0f)));
}

/// @brief Overlaps is `true` when one box contains the other.
TEST_F(AABBTest, OverlapsIsTrueWhenOneBoxContainsTheOther)
{
    EXPECT_TRUE(Box(math::Vector3::ZERO, 10.0f).Overlaps(Box(math::Vector3(1.0f, 2.0f, 3.0f), 0.5f)));
}

/// @brief Overlaps is symmetric.
TEST_F(AABBTest, OverlapsIsSymmetric)
{
    for (int i = 0; i < 128; ++i) {
        const math::Vector3 centerA = Rng().NextVector3(-5.0f, 5.0f);
        const math::Vector3 centerB = Rng().NextVector3(-5.0f, 5.0f);
        const physics::AABB a       = Box(centerA, 1.0f);
        const physics::AABB b       = Box(centerB, 2.0f);

        EXPECT_EQ(a.Overlaps(b), b.Overlaps(a));
    }
}

/// @name 合成

/// @brief Merge contains both inputs.
TEST_F(AABBTest, MergeContainsBothInputs)
{
    const physics::AABB a = Box(math::Vector3(-3.0f, 0.0f, 0.0f), 1.0f);
    const physics::AABB b = Box(math::Vector3(4.0f, 2.0f, -1.0f), 0.5f);

    const physics::AABB merged = a.Merge(b);

    EXPECT_VEC3_NEAR(merged.min, math::Vector3(-4.0f, -1.0f, -1.5f), testkit::kTolerance);
    EXPECT_VEC3_NEAR(merged.max, math::Vector3(4.5f, 2.5f, 1.0f), testkit::kTolerance);
}

/// @brief Merge with itself is unchanged.
TEST_F(AABBTest, MergeWithItselfIsUnchanged)
{
    const physics::AABB a      = Box(math::Vector3(1.0f, -2.0f, 3.0f), 2.0f);
    const physics::AABB merged = a.Merge(a);

    EXPECT_VEC3_NEAR(merged.min, a.min, testkit::kTolerance);
    EXPECT_VEC3_NEAR(merged.max, a.max, testkit::kTolerance);
}

/// @brief Merge is commutative.
TEST_F(AABBTest, MergeIsCommutative)
{
    for (int i = 0; i < 64; ++i) {
        const math::Vector3 centerA = Rng().NextVector3(-5.0f, 5.0f);
        const math::Vector3 centerB = Rng().NextVector3(-5.0f, 5.0f);
        const physics::AABB a       = Box(centerA, 1.0f);
        const physics::AABB b       = Box(centerB, 3.0f);

        EXPECT_VEC3_NEAR(a.Merge(b).min, b.Merge(a).min, testkit::kTolerance);
        EXPECT_VEC3_NEAR(a.Merge(b).max, b.Merge(a).max, testkit::kTolerance);
    }
}

/// @brief Checks merged box overlaps both inputs.
TEST_F(AABBTest, MergedBoxOverlapsBothInputs)
{
    for (int i = 0; i < 64; ++i) {
        const math::Vector3 centerA = Rng().NextVector3(-10.0f, 10.0f);
        const math::Vector3 centerB = Rng().NextVector3(-10.0f, 10.0f);
        const physics::AABB a       = Box(centerA, 1.0f);
        const physics::AABB b       = Box(centerB, 1.0f);

        const physics::AABB merged = a.Merge(b);

        EXPECT_TRUE(merged.Overlaps(a));
        EXPECT_TRUE(merged.Overlaps(b));
    }
}

/// @name 中心と半径

/// @brief Center and extents reconstruct the original bounds.
TEST_F(AABBTest, CenterAndExtentsReconstructTheOriginalBounds)
{
    const physics::AABB a = {math::Vector3(-2.0f, 1.0f, 0.0f), math::Vector3(4.0f, 5.0f, 6.0f)};

    EXPECT_VEC3_NEAR(a.Center() - a.Extents(), a.min, testkit::kTolerance);
    EXPECT_VEC3_NEAR(a.Center() + a.Extents(), a.max, testkit::kTolerance);
}

} // namespace fbzz::tests
