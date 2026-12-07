/// @file    ScriptEvent.cpp
/// @brief   スクリプト間イベントバスの実装。
/// @author  Hasegawa Jin
/// @date    2026-08-16
#include <Engine/Scene/Scripting/ScriptEvent.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Profiler/ScriptProfiler.hpp>
#include "ScriptEventBusState.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {
namespace {

/// @note プロセス既定のイベントバス状態。テストが ScopedScriptEventBusState で差し替えない限りこれが現在になる。
script_event_detail::ScriptEventBusState g_defaultState;
script_event_detail::ScriptEventBusState* g_currentState = &g_defaultState;

using script_event_detail::Subscription;

script_event_detail::ScriptEventBusState& Bus()
{
    return *g_currentState;
}

/// @note canceled になった購読を実際に取り除く。配信の入れ子が完全に抜けたときだけ行う。
void CompactIfIdle()
{
    if (Bus().publishDepth > 0) {
        return;
    }
    for (auto it = Bus().channels.begin(); it != Bus().channels.end();) {
        auto& subs = it->second;
        subs.erase(std::remove_if(subs.begin(), subs.end(),
                                  [](const Subscription& s) { return s.canceled; }),
                   subs.end());
        it = subs.empty() ? Bus().channels.erase(it) : std::next(it);
    }
}

} // namespace

namespace script_event_detail {

ScriptEventBusState& CurrentScriptEventBusState()
{
    return Bus();
}

ScriptEventBusState* SetCurrentScriptEventBusState(ScriptEventBusState* state)
{
    ScriptEventBusState* const previous = g_currentState;
    g_currentState = state ? state : &g_defaultState;
    return previous;
}

} // namespace script_event_detail

ScriptEventToken ScriptEventBus::SubscribeRaw(Script* owner,
                                              std::string_view channel,
                                              RawHandler handler)
{
    if (channel.empty() || !handler || Bus().nextId == 0) {
        return {};
    }

    Subscription subscription{};
    subscription.id      = Bus().nextId++;
    subscription.owner   = owner;
    subscription.handler = std::make_shared<RawHandler>(std::move(handler));

    const ScriptEventToken token{ subscription.id };
    Bus().channels[std::string(channel)].push_back(std::move(subscription));

    // Script の破棄は UnsubscribeOwner(this) で一括解除し、購読ごとの解除関数を重複登録しない。
    return token;
}

void ScriptEventBus::Unsubscribe(ScriptEventToken token)
{
    if (!token.IsValid()) {
        return;
    }
    for (auto& [channel, subs] : Bus().channels) {
        for (auto& subscription : subs) {
            if (subscription.id != token.id) {
                continue;
            }
            subscription.canceled = true;
            CompactIfIdle();
            return;
        }
    }
}

void ScriptEventBus::UnsubscribeOwner(Script* owner)
{
    if (!owner) {
        return;
    }
    for (auto& [channel, subs] : Bus().channels)
        for (auto& subscription : subs)
            if (subscription.owner == owner) {
                subscription.canceled = true;
            }
    CompactIfIdle();
}

void ScriptEventBus::PublishRaw(std::string_view channel, const void* payload)
{
    const auto it = Bus().channels.find(std::string(channel));
    if (it == Bus().channels.end()) {
        return;
    }
    // callback 内の別 channel 登録による rehash 後も、node の文字列参照は有効。
    /// @see https://eel.is/c++draft/unord.req.general#9 rehash による iterator 失効と要素参照の契約。
    const std::string& channelName = it->first;

    ++Bus().publishDepth;
    // 開始時点の件数までを走査し、配信中に増えた購読は次回の Publish から届ける。
    const size_t initialCount = it->second.size();
    for (size_t i = 0; i < initialCount; ++i) {
        // 呼出し側の文字列は callback が変更し得るため、登録表が所有する鍵で取り直す。
        auto& subs = Bus().channels[channelName];
        if (i >= subs.size()) {
            break;
        }
        if (subs[i].canceled) {
            continue;
        }
        // 持ち主のスクリプトが無効 (自身が無効・親ごと無効化) なら配らない。購読は残すので、有効に戻せば何もせずまた届く。
        // Update と同じ規則にしないと、止めたはずのオブジェクトがイベントにだけ反応し続ける。
        if (const Script* owner = subs[i].owner; owner && !ScriptProxyFor<ScriptSceneProxy>(owner).IsActiveAndEnabled()) {
            continue;
        }
        const auto handler = subs[i].handler;
        if (handler && *handler) {
            if (auto* owner = subs[i].owner) {
                owner->ExecuteProfiledCallback([&] { (*handler)(payload); }, ScriptCallbackKind::EVENT_HANDLER, channelName.c_str());
            } else {
                (*handler)(payload);
            }
        }
    }
    --Bus().publishDepth;

    CompactIfIdle();
}

void ScriptEventBus::Clear()
{
    // Clear も個別解除と同じ安全点で破棄し、進行中の鍵参照・件数・再入深さを保持する。
    for (auto& [channel, subs] : Bus().channels)
        for (auto& subscription : subs) {
            subscription.canceled = true;
        }
    CompactIfIdle();
}

size_t ScriptEventBus::SubscriptionCount()
{
    size_t count = 0;
    for (const auto& [channel, subs] : Bus().channels) {
        count += std::count_if(subs.begin(), subs.end(),
                               [](const Subscription& s) { return !s.canceled; });
    }
    return count;
}

} // namespace fbzz::scene
