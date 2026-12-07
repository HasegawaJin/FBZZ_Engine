/// @file    ScriptEventBusStateTests.cpp
/// @brief   独立した ScriptEventBusState が購読表と購読 ID を共有しないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Engine/Scene/Scripting/ScriptEvent.hpp>
#include "../../../../../Engine/src/Scene/Scripting/ScriptEventBusState.hpp"

namespace fbzz::tests {

class ScriptEventBusStateTest : public testkit::Fixture {};

/// @brief 片方の状態への購読は、もう片方の状態への配信では呼ばれず、購読数と ID の払い出しも別になる。
TEST_F(ScriptEventBusStateTest, SubscriptionsAndIdsStayInsideTheirOwnState)
{
    scene::script_event_detail::ScriptEventBusState first;
    scene::script_event_detail::ScriptEventBusState second;
    int firstCalls = 0;
    scene::ScriptEventToken firstToken;
    {
        scene::script_event_detail::ScopedScriptEventBusState scope(first);
        firstToken = scene::ScriptEventBus::SubscribeRaw(nullptr, "StateTestChannel", [&](const void*) { ++firstCalls; });
        EXPECT_TRUE(firstToken.IsValid());
        EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 1U);
        scene::ScriptEventBus::PublishRaw("StateTestChannel", nullptr);
    }
    EXPECT_EQ(firstCalls, 1);
    {
        scene::script_event_detail::ScopedScriptEventBusState scope(second);
        EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 0U);
        scene::ScriptEventBus::PublishRaw("StateTestChannel", nullptr);
        const auto secondToken = scene::ScriptEventBus::SubscribeRaw(nullptr, "StateTestChannel", [](const void*) {});
        EXPECT_EQ(secondToken.id, firstToken.id);
        scene::ScriptEventBus::Clear();
        EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 0U);
    }
    EXPECT_EQ(firstCalls, 1);
    {
        scene::script_event_detail::ScopedScriptEventBusState scope(first);
        EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 1U);
        scene::ScriptEventBus::Unsubscribe(firstToken);
        EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 0U);
    }
}

} // namespace fbzz::tests
