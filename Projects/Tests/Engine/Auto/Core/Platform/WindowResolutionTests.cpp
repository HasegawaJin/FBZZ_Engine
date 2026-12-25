/// @file    WindowResolutionTests.cpp
/// @brief   モニターの解像度の一覧が、使い回されても同じ内容と並びで返ることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#include <TestKit/TestKit.hpp>
#include <Engine/Core/Platform/Window.hpp>
#include <algorithm>
#include <functional>

namespace fbzz::tests {

/// @brief Resolutions stay the same from the largest down when asked again.
TEST(WindowResolutionTest, ResolutionsStayTheSameFromTheLargestDownWhenAskedAgain)
{
    const core::Window window;
    const core::Window other;

    const auto first = window.EnumerateResolutions();

    EXPECT_EQ(window.EnumerateResolutions(), first);
    EXPECT_EQ(other.EnumerateResolutions(), first);
    EXPECT_TRUE(std::is_sorted(first.begin(), first.end(), std::greater<>()));
    EXPECT_EQ(std::adjacent_find(first.begin(), first.end()), first.end());
}

} // namespace fbzz::tests
