/// @file    AggregateMemberCountTests.cpp
/// @brief   AggregateMemberCount が集成体の直下のメンバー数を、配列や入れ子を 1 つと数えて返すことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Core/Util/AggregateMemberCount.hpp>
#include <string>

namespace fbzz::tests {
namespace {

struct EmptyAggregate {};

struct PlainAggregate {
    int a = 0;
    float b = 1.0f;
    bool c = false;
};

struct ArrayAggregate {
    float color[3] = {0.0f, 0.0f, 0.0f};
    int count = 0;
};

struct NestedAggregate {
    PlainAggregate inner;
    ArrayAggregate other;
    std::string name;
};

enum class SampleEnum { A, B };

struct EnumAggregate {
    SampleEnum mode = SampleEnum::A;
    unsigned value = 0;
};

static_assert(util::AggregateMemberCount<EmptyAggregate> == 0);
static_assert(util::AggregateMemberCount<PlainAggregate> == 3);
static_assert(util::AggregateMemberCount<ArrayAggregate> == 2);
static_assert(util::AggregateMemberCount<NestedAggregate> == 3);
static_assert(util::AggregateMemberCount<EnumAggregate> == 2);

} // namespace

/// @brief 実行時にも値を読めること (constexpr の値がそのまま使える) を確かめる。
TEST(AggregateMemberCountTest, CountsDirectMembersOnly)
{
    EXPECT_EQ(util::AggregateMemberCount<PlainAggregate>, 3u);
    EXPECT_EQ(util::AggregateMemberCount<ArrayAggregate>, 2u);
    EXPECT_EQ(util::AggregateMemberCount<NestedAggregate>, 3u);
}

} // namespace fbzz::tests
