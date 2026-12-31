/// @file    CursorContextTests.cpp
/// @brief   Verifies that independent CursorContext objects do not share requests, shape, or suppression.
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include "../../../../../Engine/src/Core/Platform/CursorContext.hpp"

namespace fbzz::tests {

class CursorContextTest : public testkit::Fixture {};

/// @brief Requests, shape, and suppression written under one context are invisible under another.
TEST_F(CursorContextTest, RequestsShapeAndSuppressionStayInsideTheirOwnContext)
{
    core::cursor_detail::CursorContext first;
    core::cursor_detail::CursorContext second;
    {
        core::cursor_detail::ScopedCursorContext scope(first);
        core::Cursor::SetSuppressed(true);
        const auto id = core::Cursor::Push(core::CursorPolicy{core::CursorLockMode::Confined, true});
        EXPECT_NE(id, core::kInvalidCursorRequest);
        core::Cursor::SetShape(core::CursorShape::Grab);
        EXPECT_EQ(core::Cursor::GetRequestCount(), 1U);
        core::Cursor::ClearRequests();
        // 抑止したまま積む。抑止を解くと OS への拘束 (Application のウィンドウ) に触れるため、Application の無いテストでは解かない。
        (void)core::Cursor::Push(core::CursorPolicy{core::CursorLockMode::Confined, true});
    }
    {
        core::cursor_detail::ScopedCursorContext scope(second);
        EXPECT_EQ(core::Cursor::GetRequestCount(), 0U);
        EXPECT_EQ(core::Cursor::GetShape(), core::CursorShape::Default);
        EXPECT_FALSE(core::Cursor::IsSuppressed());
    }
    {
        core::cursor_detail::ScopedCursorContext scope(first);
        EXPECT_EQ(core::Cursor::GetRequestCount(), 1U);
        EXPECT_EQ(core::Cursor::GetShape(), core::CursorShape::Default);
        core::Cursor::ClearRequests();
    }
}

} // namespace fbzz::tests
