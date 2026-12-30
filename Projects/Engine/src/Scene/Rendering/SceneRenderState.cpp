/// @file    SceneRenderState.cpp
/// @brief   Scene が保持する描画向け実行時状態の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "Engine/Scene/Rendering/SceneRenderState.hpp"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

namespace fbzz::scene {

void SceneRenderState::Clear()
{
    // 実行時の上書きと、消える物の線を捨てる。静的な影の変更番号は単調に保つ。
    m_runtimeCustomPostProcessParameters.clear();
    m_colliderLines = {};
    m_completedMaterialSync.reset();
}

bool SceneRenderState::SetRuntimeCustomPostProcessParameter(
    const std::string& effectName, size_t parameterIndex, std::optional<float> value)
{
    if (effectName.empty()) {
        return false;
    }
    if (parameterIndex >= std::tuple_size_v<CustomPostProcessSlots>) {
        return false;
    }

    // 初回の上書きだけ効果名を登録し、以降は同じスロットを更新する。
    if (value) {
        if (!std::isfinite(*value)) {
            return false;
        }
        m_runtimeCustomPostProcessParameters[effectName][parameterIndex] = value;
        return true;
    }

    // 解除は登録済みの値だけに作用する。全スロットを解除した名前は保持しない。
    const auto found = m_runtimeCustomPostProcessParameters.find(effectName);
    if (found == m_runtimeCustomPostProcessParameters.end()) {
        return true;
    }
    auto& slots = found->second;
    slots[parameterIndex].reset();
    if (std::none_of(slots.begin(), slots.end(), [](const auto& slot) { return slot.has_value(); })) {
        m_runtimeCustomPostProcessParameters.erase(found);
    }
    return true;
}

void SceneRenderState::ApplyRuntimeCustomPostProcessParameters(renderer::PostProcessSettings& settings) const
{
    if (m_runtimeCustomPostProcessParameters.empty()) {
        return;
    }

    // このビューに採用された効果を名前で照合し、指定された成分だけを差し替える。
    for (auto& effect : settings.customEffects) {
        const auto found = m_runtimeCustomPostProcessParameters.find(effect.name);
        if (found == m_runtimeCustomPostProcessParameters.end()) {
            continue;
        }
        const auto& slots = found->second;
        for (size_t parameterIndex = 0; parameterIndex < slots.size(); ++parameterIndex) {
            if (slots[parameterIndex]) {
                effect.parameters[parameterIndex] = *slots[parameterIndex];
            }
        }
    }
}

} // namespace fbzz::scene
