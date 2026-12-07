/// @file    InputActionMapContextTests.cpp
/// @brief   独立した MapContext がアクション定義と有効フラグを共有しないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Engine/Input/InputActionMap.hpp>
#include "../../../../Engine/src/Input/InputActionMapState.hpp"

namespace fbzz::tests {

class InputActionMapContextTest : public testkit::Fixture {};

/// @brief 片方の状態へ足したアクションと無効化は、もう片方の状態から見えない。
TEST_F(InputActionMapContextTest, ActionsAndEnabledFlagStayInsideTheirOwnContext)
{
    input::action_map_detail::MapContext first;
    input::action_map_detail::MapContext second;
    {
        input::action_map_detail::ScopedMapContext scope(first);
        input::InputAction action;
        action.name = "ContextTestAction";
        EXPECT_TRUE(input::InputActionMap::AddAction(action));
        input::InputActionMap::SetEnabled(false);
        EXPECT_NE(input::InputActionMap::FindAction("ContextTestAction"), nullptr);
        EXPECT_FALSE(input::InputActionMap::IsEnabled());
    }
    {
        input::action_map_detail::ScopedMapContext scope(second);
        EXPECT_EQ(input::InputActionMap::FindAction("ContextTestAction"), nullptr);
        EXPECT_TRUE(input::InputActionMap::GetActions().empty());
        EXPECT_TRUE(input::InputActionMap::IsEnabled());
    }
    EXPECT_EQ(first.actions.size(), 1U);
    EXPECT_FALSE(first.enabled);
}

} // namespace fbzz::tests
