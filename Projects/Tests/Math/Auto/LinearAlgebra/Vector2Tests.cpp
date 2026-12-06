/// @file    Vector2Tests.cpp
/// @brief   Vector2 の長さ・正規化・内積・補間・誤差込み等値判定の契約を固定する。
/// @author  Hasegawa Jin
/// @date    2026-09-08
///
/// UI とスクリーン座標が全部この型を通る。壊れると «少しずれた» 見た目だけが残り、
/// どのレイヤーの計算が狂ったのか最後まで分からなくなる。
#include <TestKit/TestKit.hpp>

#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>

#include <limits>

namespace fbzz::tests {

class Vector2Test : public testkit::Fixture {};

/// @name 長さと正規化

/// @brief Length squared matches length squared.
TEST_F(Vector2Test, LengthSquaredMatchesLengthSquared)
{
    const math::Vector2 v(3.0f, 4.0f);

    EXPECT_NEAR(v.LengthSq(), v.Length() * v.Length(), testkit::kTolerance);
    EXPECT_NEAR(v.Length(), 5.0f, testkit::kTolerance);
}

/// @brief Normalizing a nonzero input produces a unit-length result.
TEST_F(Vector2Test, NormalizedProducesUnitLength)
{
    for (int i = 0; i < 64; ++i) {
        const math::Vector2 v = Rng().NextVector2(-100.0f, 100.0f);
        if (v.LengthSq() < math::EPSILON) {
            continue;
        }

        EXPECT_NEAR(v.Normalized().Length(), 1.0f, testkit::kTolerance);
    }
}

/// @brief Normalized preserves direction.
TEST_F(Vector2Test, NormalizedPreservesDirection)
{
    const math::Vector2 v(0.0f, -7.5f);

    EXPECT_VEC2_NEAR(v.Normalized(), math::Vector2(0.0f, -1.0f), testkit::kTolerance);
}

/// @name 内積

/// @brief Dot is zero for perpendicular axes.
TEST_F(Vector2Test, DotIsZeroForPerpendicularAxes)
{
    EXPECT_NEAR(math::Vector2::Dot({1.0f, 0.0f}, {0.0f, 1.0f}), 0.0f, testkit::kTolerance);
}

/// @brief Dot is commutative.
TEST_F(Vector2Test, DotIsCommutative)
{
    for (int i = 0; i < 64; ++i) {
        const math::Vector2 a = Rng().NextVector2(-10.0f, 10.0f);
        const math::Vector2 b = Rng().NextVector2(-10.0f, 10.0f);

        EXPECT_NEAR(math::Vector2::Dot(a, b), math::Vector2::Dot(b, a), testkit::kTolerance);
    }
}

/// @brief The dot product of a vector with itself equals its squared length.
TEST_F(Vector2Test, DotWithItselfEqualsLengthSquared)
{
    const math::Vector2 v = Rng().NextVector2(-10.0f, 10.0f);

    EXPECT_NEAR(math::Vector2::Dot(v, v), v.LengthSq(), testkit::kTolerance);
}

/// @name 補間と演算子

/// @brief Lerp returns the endpoints at zero and one.
TEST_F(Vector2Test, LerpReturnsTheEndpointsAtZeroAndOne)
{
    const math::Vector2 a(1.0f, 2.0f);
    const math::Vector2 b(-4.0f, 0.5f);

    EXPECT_VEC2_NEAR(math::Vector2::Lerp(a, b, 0.0f), a, testkit::kTolerance);
    EXPECT_VEC2_NEAR(math::Vector2::Lerp(a, b, 1.0f), b, testkit::kTolerance);
}

/// @brief Lerp at midpoint is the average.
TEST_F(Vector2Test, LerpAtMidpointIsTheAverage)
{
    const math::Vector2 a(0.0f, 0.0f);
    const math::Vector2 b(2.0f, -6.0f);

    EXPECT_VEC2_NEAR(math::Vector2::Lerp(a, b, 0.5f), math::Vector2(1.0f, -3.0f),
                     testkit::kTolerance);
}

/// @brief Compound assignment matches the binary operator.
TEST_F(Vector2Test, CompoundAssignmentMatchesTheBinaryOperator)
{
    const math::Vector2 a(1.0f, 2.0f);
    const math::Vector2 b(4.0f, -5.0f);

    math::Vector2 sum = a;
    sum += b;
    math::Vector2 difference = a;
    difference -= b;

    EXPECT_VEC2_NEAR(sum, a + b, testkit::kTolerance);
    EXPECT_VEC2_NEAR(difference, a - b, testkit::kTolerance);
}

/// @brief Division is the inverse of scaling.
TEST_F(Vector2Test, DivisionIsTheInverseOfScaling)
{
    const math::Vector2 v(3.0f, -8.0f);

    EXPECT_VEC2_NEAR((v * 4.0f) / 4.0f, v, testkit::kTolerance);
}

/// @name 等値判定

/// @brief Equality accepts a component difference below epsilon.
TEST_F(Vector2Test, EqualityToleratesDifferencesBelowEpsilon)
{
    // operator== は誤差込みの比較。ビット一致ではないことを契約として固定する。
    const math::Vector2 a(0.0f, 0.0f);
    const math::Vector2 b(math::EPSILON * 0.5f, 0.0f);

    EXPECT_TRUE(a == b);
    EXPECT_FALSE(a != b);
}

/// @brief Equality rejects differences above `epsilon`.
TEST_F(Vector2Test, EqualityRejectsDifferencesAboveEpsilon)
{
    const math::Vector2 a(0.0f, 0.0f);
    const math::Vector2 b(0.0f, math::EPSILON * 10.0f);

    EXPECT_FALSE(a == b);
    EXPECT_TRUE(a != b);
}

/// @name IsFinite

/// @brief 全成分が有限な math::Vector2 は有限と判定される。境界の大きな値 (float の最大値) と負の零も有限である。
TEST_F(Vector2Test, IsFiniteAcceptsFiniteComponents)
{
    const float largest = std::numeric_limits<float>::max();

    EXPECT_TRUE(math::IsFinite(math::Vector2(1.0f, 1.0f)));
    EXPECT_TRUE(math::IsFinite(math::Vector2(largest, largest)));
    EXPECT_TRUE(math::IsFinite(math::Vector2(-0.0f, -0.0f)));
}

/// @brief NaN または ±無限大を 1 成分でも含む math::Vector2 は、どの成分にあっても有限でないと判定される。
TEST_F(Vector2Test, IsFiniteRejectsNonFiniteInAnyComponent)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();
    const float negativeInfinity = -infinity;
    const float badValues[] = {nan, infinity, negativeInfinity};

    for (const float bad : badValues) {
        EXPECT_FALSE(math::IsFinite(math::Vector2(bad, 0.0f)));
        EXPECT_FALSE(math::IsFinite(math::Vector2(0.0f, bad)));
    }
}

} // namespace fbzz::tests
