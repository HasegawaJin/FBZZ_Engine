/// @file    CollisionCheckTests.cpp
/// @brief   当たらない理由の説明が、理由ごとに揃っていることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <Editor/Diagnostics/Physics/CollisionCheck.hpp>

#include <set>
#include <string>

namespace fbzz::tests {

/// @brief どの理由にも、ほかと区別できる名前と説明がある。足し忘れた理由は最後の理由の説明になり、名前が重なる。
TEST(CollisionCheckTest, EveryVerdictHasItsOwnCodeAndReason)
{
    std::set<std::string> codes;
    std::set<std::string> reasons;
    constexpr int COUNT = static_cast<int>(scene::CollisionVerdict::NEAR_MISS) + 1;
    for (int index = 0; index < COUNT; ++index) {
        const editor::CollisionReason& reason = editor::DescribeCollisionVerdict(static_cast<scene::CollisionVerdict>(index));
        codes.insert(reason.code);
        reasons.insert(reason.reason);
    }

    EXPECT_EQ(codes.size(), static_cast<std::size_t>(COUNT));
    EXPECT_EQ(reasons.size(), static_cast<std::size_t>(COUNT));
}

/// @brief 触れていない理由には、必ず直し方を添える。
TEST(CollisionCheckTest, EveryReasonForNotCollidingComesWithARemedy)
{
    for (int index = 0; index <= static_cast<int>(scene::CollisionVerdict::NEAR_MISS); ++index) {
        const auto verdict = static_cast<scene::CollisionVerdict>(index);
        const bool touching = verdict == scene::CollisionVerdict::TOUCHING;
        EXPECT_EQ(editor::DescribeCollisionVerdict(verdict).remedy == nullptr, touching) << index;
    }
}

} // namespace fbzz::tests
