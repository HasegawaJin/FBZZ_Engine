/// @file    ActiveWeather.cpp
/// @brief   描画に効かせる天候の選択。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#include "ActiveWeather.hpp"
#include <Engine/Scene/Components/Environment/WeatherComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <algorithm>
#include <vector>

namespace fbzz::scene {

ActiveWeather FindActiveWeather(Scene& scene)
{
    ActiveWeather result;
    const auto entities = scene.GetEntities<WeatherComponent>();
    if (entities.empty()) {
        return result;
    }
    // コールバックなしの走査で容量のみ保持し、Scene の所有順で最初の天候を選ぶ。
    thread_local std::vector<EntityID> candidates;
    candidates.assign(entities.begin(), entities.end());
    scene.SortEntitiesBySceneOrder(candidates);
    for (const auto entity : candidates) {
        auto* go = scene.GetGameObject(entity);
        if (!go || !go->activeInHierarchy()) {
            continue;
        }
        const auto* weather = go->GetComponent<WeatherComponent>();
        if (!weather || !weather->enabled) {
            continue;
        }
        result.wetness      = std::clamp(weather->wetness, 0.0f, 1.0f);
        result.darkening    = std::clamp(weather->darkening, 0.0f, 1.0f);
        result.puddleAmount = std::clamp(weather->puddleAmount, 0.0f, 1.0f);
        // シーンに 1 つ想定。環境風と同じ扱い
        break;
    }
    candidates.clear();
    return result;
}

} // namespace fbzz::scene
