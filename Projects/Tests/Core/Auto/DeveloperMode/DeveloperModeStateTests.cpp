/// @file    DeveloperModeStateTests.cpp
/// @brief   独立した DeveloperModeState が設定値と起動強制を共有しないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include "Core/Platform/DeveloperModeState.hpp"

namespace fbzz::tests {

class DeveloperModeStateTest : public testkit::Fixture {};

/// @brief 片方の状態に書いた設定値と起動強制はもう片方から見えず、スコープを抜けると元の状態へ戻る。
TEST_F(DeveloperModeStateTest, PreferenceAndLaunchFlagStayInsideTheirOwnState)
{
    core::developer_mode_detail::DeveloperModeState first;
    core::developer_mode_detail::DeveloperModeState second;
    const bool previousEnabled = core::DeveloperMode::IsEnabled();
    {
        core::developer_mode_detail::ScopedDeveloperModeState scope(first);
        core::DeveloperMode::SetPreference(true);
        EXPECT_TRUE(core::DeveloperMode::IsEnabled());
    }
    {
        core::developer_mode_detail::ScopedDeveloperModeState scope(second);
        EXPECT_FALSE(core::DeveloperMode::Preference());
        EXPECT_FALSE(core::DeveloperMode::IsEnabled());
    }
    EXPECT_TRUE(first.preference);
    EXPECT_FALSE(second.preference);
    EXPECT_EQ(core::DeveloperMode::IsEnabled(), previousEnabled);
}

} // namespace fbzz::tests
