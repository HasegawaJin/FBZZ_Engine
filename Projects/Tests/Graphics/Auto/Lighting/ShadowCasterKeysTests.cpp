/// @file    ShadowCasterKeysTests.cpp
/// @brief   影 caster の光源方向の深度キーと、静的深度の再利用に使う署名の混ぜ方を GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/Features/Geometry/Lighting/ShadowCasterKeys.hpp"
#include <cstdint>

namespace fbzz::tests {
namespace {
using namespace renderer::shadow_detail;

class ShadowCasterKeysTest : public testkit::Fixture {};

/// @brief ライトビューの第 3 行 (ライト前方への射影) で中心を射影した値が深度キーになる。
TEST_F(ShadowCasterKeysTest, LightDepthKeyProjectsCenterOntoViewRowThree)
{
    math::Matrix4 view{};
    view.m[2][0] = 1.0f;
    view.m[2][1] = 2.0f;
    view.m[2][2] = 3.0f;
    view.m[2][3] = 10.0f;
    EXPECT_FLOAT_EQ(ComputeLightDepthKey(view, {1.0f, 1.0f, 1.0f}), 16.0f);
    EXPECT_FLOAT_EQ(ComputeLightDepthKey(view, {0.0f, 0.0f, 0.0f}), 10.0f);
}

/// @brief 平行移動項はすべての caster に同じ定数として乗るので、並び順を変えない。
TEST_F(ShadowCasterKeysTest, LightDepthKeyOrderIsIndependentOfTranslationTerm)
{
    math::Matrix4 nearView{};
    math::Matrix4 farView{};
    for (auto* view : {&nearView, &farView}) {
        view->m[2][0] = 0.0f;
        view->m[2][1] = 0.0f;
        view->m[2][2] = 1.0f;
    }
    nearView.m[2][3] = 0.0f;
    farView.m[2][3] = 500.0f;
    const math::Vector3 front{0.0f, 0.0f, 1.0f};
    const math::Vector3 back{0.0f, 0.0f, 9.0f};
    EXPECT_LT(ComputeLightDepthKey(nearView, front), ComputeLightDepthKey(nearView, back));
    EXPECT_LT(ComputeLightDepthKey(farView, front), ComputeLightDepthKey(farView, back));
}

/// @brief 同じ値列は同じ署名になり、値が 1 つ違えば署名が変わる。
TEST_F(ShadowCasterKeysTest, ContentHashIsDeterministicAndValueSensitive)
{
    uint64_t first = CONTENT_HASH_OFFSET;
    uint64_t second = CONTENT_HASH_OFFSET;
    uint64_t different = CONTENT_HASH_OFFSET;
    AppendContentHash(first, 7);
    AppendContentHash(first, 9);
    AppendContentHash(second, 7);
    AppendContentHash(second, 9);
    AppendContentHash(different, 7);
    AppendContentHash(different, 10);
    EXPECT_EQ(first, second);
    EXPECT_NE(first, different);
    EXPECT_NE(first, CONTENT_HASH_OFFSET);
}

/// @brief 混ぜる順序が違えば署名も変わる (タイルの再割当を検知できる)。
TEST_F(ShadowCasterKeysTest, ContentHashDependsOnAppendOrder)
{
    uint64_t forward = CONTENT_HASH_OFFSET;
    uint64_t reverse = CONTENT_HASH_OFFSET;
    AppendContentHash(forward, 1);
    AppendContentHash(forward, 2);
    AppendContentHash(reverse, 2);
    AppendContentHash(reverse, 1);
    EXPECT_NE(forward, reverse);
}

/// @brief 行列の要素が 1 つ違えば署名が変わり、同じ行列なら同じ署名になる。
TEST_F(ShadowCasterKeysTest, MatrixContentHashDetectsSingleElementChange)
{
    math::Matrix4 matrix{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            matrix.m[row][column] = static_cast<float>(row * 4 + column);
        }
    }
    math::Matrix4 changed = matrix;
    changed.m[3][2] += 0.5f;
    uint64_t original = CONTENT_HASH_OFFSET;
    uint64_t same = CONTENT_HASH_OFFSET;
    uint64_t other = CONTENT_HASH_OFFSET;
    AppendMatrixContentHash(original, matrix);
    AppendMatrixContentHash(same, matrix);
    AppendMatrixContentHash(other, changed);
    EXPECT_EQ(original, same);
    EXPECT_NE(original, other);
}

/// @brief 行列の署名は 16 要素を行優先で 1 つずつ混ぜた署名と一致する。
TEST_F(ShadowCasterKeysTest, MatrixContentHashEqualsElementWiseAppend)
{
    math::Matrix4 matrix{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            matrix.m[row][column] = 0.25f * static_cast<float>(row + 1) - static_cast<float>(column);
        }
    }
    uint64_t bulk = CONTENT_HASH_OFFSET;
    uint64_t manual = CONTENT_HASH_OFFSET;
    AppendMatrixContentHash(bulk, matrix);
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            AppendContentHash(manual, std::bit_cast<uint32_t>(matrix.m[row][column]));
        }
    }
    EXPECT_EQ(bulk, manual);
}

} // namespace
} // namespace fbzz::tests
