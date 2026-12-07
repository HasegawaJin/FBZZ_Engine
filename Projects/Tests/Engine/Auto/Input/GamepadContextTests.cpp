/// @file    GamepadContextTests.cpp
/// @brief   独立した GamepadContext が接続・ボタン・軸の状態を共有しないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Engine/Input/Gamepad.hpp>
#include "../../../../Engine/src/Input/GamepadState.hpp"

namespace fbzz::tests {

class GamepadContextTest : public testkit::Fixture {};

/// @brief 片方の状態に書いた接続・ボタン・軸は、もう片方の状態から見えない。
TEST_F(GamepadContextTest, ConnectionButtonsAndAxesStayInsideTheirOwnContext)
{
    input::gamepad_detail::GamepadContext first;
    input::gamepad_detail::GamepadContext second;
    first.pads[1].connected = true;
    first.pads[1].current[static_cast<size_t>(input::GamepadButton::A)] = true;
    first.pads[1].axes[static_cast<size_t>(input::GamepadAxis::LEFT_STICK_X)] = 0.5f;
    {
        input::gamepad_detail::ScopedGamepadContext scope(first);
        EXPECT_TRUE(input::Gamepad::IsConnected(1));
        EXPECT_EQ(input::Gamepad::GetFirstConnectedPad(), 1);
        EXPECT_TRUE(input::Gamepad::ButtonHeld(input::GamepadButton::A, 1));
        EXPECT_FLOAT_EQ(input::Gamepad::Axis(input::GamepadAxis::LEFT_STICK_X, 1), 0.5f);
    }
    {
        input::gamepad_detail::ScopedGamepadContext scope(second);
        EXPECT_FALSE(input::Gamepad::IsConnected(1));
        EXPECT_EQ(input::Gamepad::GetFirstConnectedPad(), -1);
        EXPECT_FALSE(input::Gamepad::ButtonHeld(input::GamepadButton::A, 1));
        EXPECT_FLOAT_EQ(input::Gamepad::Axis(input::GamepadAxis::LEFT_STICK_X, 1), 0.0f);
    }
}

} // namespace fbzz::tests
