/// @file    ValidationMessageFilterTests.cpp
/// @brief   検証メッセージの繰り返しがログを埋めず、数は失われないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <TestKit/TestKit.hpp>
#include "RHI/Platform/ValidationMessageFilter.hpp"

#include <cstdint>
#include <string>

namespace fbzz::tests {
namespace {
using renderer::ValidationMessageFilter;
using Decision = ValidationMessageFilter::Decision;

class ValidationMessageFilterTest : public testkit::Fixture {
protected:
    ValidationMessageFilter m_filter; ///< 試験対象。
};
} // namespace

/// @brief 同じ文は最初の数件だけ出し、最後の 1 件でそれと分かるようにする。違う文は止めない。
TEST_F(ValidationMessageFilterTest, RepeatedTextIsShownOnlyAFewTimes)
{
    for (uint32_t index = 1; index < ValidationMessageFilter::SAME_TEXT_LIMIT; ++index) {
        EXPECT_EQ(m_filter.Accept(820, "clear value mismatch"), Decision::SHOW) << index;
    }
    EXPECT_EQ(m_filter.Accept(820, "clear value mismatch"), Decision::SHOW_LAST);
    EXPECT_EQ(m_filter.Accept(820, "clear value mismatch"), Decision::COUNT_ONLY);

    EXPECT_EQ(m_filter.Accept(820, "another resource"), Decision::SHOW);
    EXPECT_EQ(m_filter.Accept(1, "clear value mismatch"), Decision::SHOW);
}

/// @brief 本文にアドレスが入って毎回違う文になっても、番号ごとの上限で止まる。
TEST_F(ValidationMessageFilterTest, ChangingTextIsLimitedPerId)
{
    uint32_t shown = 0;
    for (uint32_t index = 0; index < 1000; ++index) {
        if (m_filter.Accept(538, "resource 0x" + std::to_string(index)) != Decision::COUNT_ONLY) {
            ++shown;
        }
    }
    EXPECT_EQ(shown, ValidationMessageFilter::SAME_ID_LIMIT);
}

/// @brief 出さなかった件数は番号ごとに分かり、全部出した番号は集計に載らない。受け取った後は数え直す。
TEST_F(ValidationMessageFilterTest, SuppressedCountsAreReportedOnce)
{
    for (uint32_t index = 0; index < 100; ++index) {
        (void)m_filter.Accept(820, "clear value mismatch");
    }
    (void)m_filter.Accept(1, "shown once");

    const auto suppressed = m_filter.TakeSuppressed();

    ASSERT_EQ(suppressed.size(), 1u);
    EXPECT_EQ(suppressed[0].id, 820);
    EXPECT_EQ(suppressed[0].total, 100u);
    EXPECT_EQ(suppressed[0].shown, ValidationMessageFilter::SAME_TEXT_LIMIT);
    EXPECT_TRUE(m_filter.TakeSuppressed().empty());
}

} // namespace fbzz::tests
