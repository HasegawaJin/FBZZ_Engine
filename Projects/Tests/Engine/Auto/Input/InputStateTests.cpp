/// @file    InputStateTests.cpp
/// @brief   Verifies that independent InputState objects do not affect each other through the Input API.
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Engine/Input/Input.hpp>
#include "../../../../Engine/src/Input/InputState.hpp"

namespace fbzz::tests {

class InputStateTest : public testkit::Fixture {};

/// @brief Injected keys and axes written under one state are invisible under another.
TEST_F(InputStateTest, InjectedKeysAndAxesStayInsideTheirOwnState)
{
    input::input_detail::InputState first;
    input::input_detail::InputState second;
    {
        input::input_detail::ScopedInputState scope(first);
        ASSERT_TRUE(input::Input::InjectKey('W', true));
        ASSERT_TRUE(input::Input::SetVirtualAxis("move", 0.5f));
        EXPECT_TRUE(input::Input::KeyHeld(input::KeyCode::W));
        EXPECT_FLOAT_EQ(input::Input::GetVirtualAxis("move"), 0.5f);
    }
    {
        input::input_detail::ScopedInputState scope(second);
        EXPECT_FALSE(input::Input::KeyHeld(input::KeyCode::W));
        EXPECT_FLOAT_EQ(input::Input::GetVirtualAxis("move"), 0.0f);
        input::Input::HandleMouseMove(12, 34);
        EXPECT_FLOAT_EQ(input::Input::MousePosition().x, 12.0f);
    }
    {
        input::input_detail::ScopedInputState scope(first);
        EXPECT_TRUE(input::Input::KeyHeld(input::KeyCode::W));
        EXPECT_FLOAT_EQ(input::Input::MousePosition().x, 0.0f);
    }
}

/// @brief Leaving a scope restores the previously current state.
TEST_F(InputStateTest, ScopeRestoresPreviousState)
{
    auto* const before = &input::input_detail::CurrentInputState();
    input::input_detail::InputState local;
    {
        input::input_detail::ScopedInputState scope(local);
        EXPECT_EQ(&input::input_detail::CurrentInputState(), &local);
    }
    EXPECT_EQ(&input::input_detail::CurrentInputState(), before);
}

} // namespace fbzz::tests
