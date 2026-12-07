/// @file    SceneReleaseNotifier.cpp
/// @brief   Scene 解放通知の購読表。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Engine/Scene/Rendering/SceneReleaseNotifier.hpp>
#include <algorithm>
#include <mutex>
#include <vector>

namespace fbzz::scene {

namespace {

struct Subscriber {
    uint64_t token = 0;                    ///< Subscribe が返した印
    ISceneReleaseListener* listener = nullptr; ///< 受け取る側。非所有
};

std::recursive_mutex g_mutex;           ///< 購読表の保護。通知中の登録解除も同じスレッドなら許す。
std::vector<Subscriber> g_subscribers;  ///< 登録順の購読表
uint64_t g_nextToken = 1;               ///< 次に払い出す印

} // namespace

uint64_t SceneReleaseNotifier::Subscribe(ISceneReleaseListener& listener)
{
    const std::lock_guard lock(g_mutex);
    const uint64_t token = g_nextToken++;
    g_subscribers.push_back({token, &listener});
    return token;
}

void SceneReleaseNotifier::Unsubscribe(uint64_t token)
{
    const std::lock_guard lock(g_mutex);
    std::erase_if(g_subscribers, [token](const Subscriber& subscriber) { return subscriber.token == token; });
}

void SceneReleaseNotifier::NotifySceneReleased(uint64_t sceneGeneration)
{
    const std::lock_guard lock(g_mutex);
    // 通知中に購読が増減しても安全なように、印の一覧を取ってから 1 件ずつ引き直す。
    std::vector<uint64_t> tokens;
    tokens.reserve(g_subscribers.size());
    for (const auto& subscriber : g_subscribers) {
        tokens.push_back(subscriber.token);
    }
    for (const uint64_t token : tokens) {
        const auto found = std::find_if(g_subscribers.begin(), g_subscribers.end(),
            [token](const Subscriber& subscriber) { return subscriber.token == token; });
        if (found != g_subscribers.end()) {
            found->listener->OnSceneReleased(sceneGeneration);
        }
    }
}

void SceneReleaseNotifier::NotifyEntityReleased(uint64_t sceneGeneration, EntityID entity, SceneGpuEntityKind kind)
{
    const std::lock_guard lock(g_mutex);
    std::vector<uint64_t> tokens;
    tokens.reserve(g_subscribers.size());
    for (const auto& subscriber : g_subscribers) {
        tokens.push_back(subscriber.token);
    }
    for (const uint64_t token : tokens) {
        const auto found = std::find_if(g_subscribers.begin(), g_subscribers.end(),
            [token](const Subscriber& subscriber) { return subscriber.token == token; });
        if (found != g_subscribers.end()) {
            found->listener->OnEntityReleased(sceneGeneration, entity, kind);
        }
    }
}

size_t SceneReleaseNotifier::SubscriberCount()
{
    const std::lock_guard lock(g_mutex);
    return g_subscribers.size();
}

} // namespace fbzz::scene
