/// @file    EventBusTests.cpp
/// @brief   ScriptEventBus の購読・解除・通知中の再入に対する安全性を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-08
/// @note 大域の購読表に破棄済みシーンの参照を残さず、通知中の変更と旧トークンを隔離する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Scene/Scripting/ScriptEvent.hpp>

#include <memory>
#include <string>
#include <vector>

namespace fbzz::tests {

class ScriptEventBusTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        scene::ScriptEventBus::Clear();
    }
    void TearDown() override
    {
        scene::ScriptEventBus::Clear();
        EngineFixture::TearDown();
    }
};

/// @brief Preserves mutable handler state across publications.
TEST_F(ScriptEventBusTest, PreservesMutableHandlerStateAcrossPublications)
{
    std::vector<int> seen;
    scene::ScriptEventBus::SubscribeRaw(nullptr, "state", [count = 0, &seen](const void*) mutable { seen.push_back(++count); });

    for (int i = 0; i < 3; ++i) scene::ScriptEventBus::PublishRaw("state", nullptr);

    EXPECT_EQ(seen, (std::vector<int>{1, 2, 3}));
}

/// @brief Reentrant growth keeps mutable handler state.
TEST_F(ScriptEventBusTest, ReentrantGrowthKeepsMutableHandlerState)
{
    std::vector<int> seen;
    scene::ScriptEventBus::SubscribeRaw(nullptr, "state", [count = 0, &seen](const void* payload) mutable {
        seen.push_back(++count);
        if (count == 1)
            for (int i = 0; i < 64; ++i) scene::ScriptEventBus::SubscribeRaw(nullptr, "state", [](const void*) {});
        if (payload) {
            scene::ScriptEventBus::PublishRaw("state", nullptr);
        }
    });

    const int event = 1;
    scene::ScriptEventBus::PublishRaw("state", &event);
    scene::ScriptEventBus::PublishRaw("state", nullptr);

    EXPECT_EQ(seen, (std::vector<int>{1, 2, 3}));
}

/// @brief Clear during invocation keeps capture alive until return.
TEST_F(ScriptEventBusTest, ClearDuringInvocationKeepsCaptureAliveUntilReturn)
{
    auto state = std::make_shared<int>(41);
    const std::weak_ptr<int> lifetime = state;
    int received = 0;
    scene::ScriptEventBus::SubscribeRaw(nullptr, "state", [state = std::move(state), &lifetime, &received](const void*) {
        scene::ScriptEventBus::Clear();
        EXPECT_FALSE(lifetime.expired());
        received = ++*state;
    });

    scene::ScriptEventBus::PublishRaw("state", nullptr);

    EXPECT_EQ(received, 42);
    EXPECT_TRUE(lifetime.expired());
    scene::ScriptEventBus::PublishRaw("state", nullptr);
    EXPECT_EQ(received, 42);
}

/// @brief Stale token cannot cancel registration after clear.
TEST_F(ScriptEventBusTest, StaleTokenCannotCancelRegistrationAfterClear)
{
    const auto oldToken = scene::ScriptEventBus::SubscribeRaw(nullptr, "channel", [](const void*) {});
    scene::ScriptEventBus::Clear();
    int calls = 0;
    const auto currentToken = scene::ScriptEventBus::SubscribeRaw(nullptr, "channel", [&](const void*) { ++calls; });

    scene::ScriptEventBus::Unsubscribe(oldToken);
    scene::ScriptEventBus::PublishRaw("channel", nullptr);

    EXPECT_NE(oldToken.id, currentToken.id);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 1u);
}

/// @brief Clear during nested delivery cancels old callbacks and defers new ones.
TEST_F(ScriptEventBusTest, ClearDuringNestedDeliveryCancelsOldCallbacksAndDefersNewOnes)
{
    int oldCalls = 0;
    int firstNewCalls = 0;
    int secondNewCalls = 0;
    scene::ScriptEventBus::SubscribeRaw(nullptr, "channel", [&](const void*) {
        scene::ScriptEventBus::Clear();
        EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 0u);
        scene::ScriptEventBus::SubscribeRaw(nullptr, "channel", [&](const void*) { ++firstNewCalls; });
        scene::ScriptEventBus::SubscribeRaw(nullptr, "channel", [&](const void*) { ++secondNewCalls; });
        scene::ScriptEventBus::PublishRaw("channel", nullptr);
    });
    scene::ScriptEventBus::SubscribeRaw(nullptr, "channel", [&](const void*) { ++oldCalls; });

    scene::ScriptEventBus::PublishRaw("channel", nullptr);

    EXPECT_EQ(oldCalls, 0);
    EXPECT_EQ(firstNewCalls, 1);
    EXPECT_EQ(secondNewCalls, 1);
    EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 2u);
    scene::ScriptEventBus::PublishRaw("channel", nullptr);
    EXPECT_EQ(firstNewCalls, 2);
    EXPECT_EQ(secondNewCalls, 2);
}

/// @brief Delivery keeps original channel when caller changes its string.
TEST_F(ScriptEventBusTest, DeliveryKeepsOriginalChannelWhenCallerChangesItsString)
{
    std::string channel = "main";
    int calls = 0;
    scene::ScriptEventBus::SubscribeRaw(nullptr, channel, [&](const void*) { channel[0] = 'x'; });
    scene::ScriptEventBus::SubscribeRaw(nullptr, channel, [&](const void*) { ++calls; });

    scene::ScriptEventBus::PublishRaw(channel, nullptr);

    EXPECT_EQ(calls, 1);
    EXPECT_EQ(scene::ScriptEventBus::SubscriptionCount(), 2u);
}

} /// @note namespace fbzz::tests
