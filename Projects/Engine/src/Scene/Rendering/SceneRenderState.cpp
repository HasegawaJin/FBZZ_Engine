/// @file    SceneRenderState.cpp
/// @brief   Scene が保持する描画向け実行時状態の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "Engine/Scene/Rendering/SceneRenderState.hpp"
#include "Engine/Core/Timing/Time.hpp"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

namespace fbzz::scene {

void SceneRenderState::Clear()
{
    // 実行時の上書きと要求列だけを捨てる。静的な影の変更番号は単調に保つ。
    ClearRuntimePostProcessSettings();
    m_runtimeCustomPostProcessParameters.clear();
    ClearUserRenderPasses();
    m_scriptDebugDrawCommands.clear();
    m_lastScriptDebugDrawTickFrame = 0;
}

void SceneRenderState::TransferRuntimeStateFrom(SceneRenderState& other) noexcept
{
    // 従来の Scene の移動代入と同じ範囲だけを移す。カスタム後処理の上書きと静的な影の変更番号は移さない。
    m_runtimePostProcessSettings = std::move(other.m_runtimePostProcessSettings);
    m_userRenderPasses = std::move(other.m_userRenderPasses);
    m_scriptDebugDrawCommands = std::move(other.m_scriptDebugDrawCommands);
    m_lastScriptDebugDrawTickFrame = other.m_lastScriptDebugDrawTickFrame;
}

renderer::PostProcessSettings& SceneRenderState::GetRuntimePostProcessSettings()
{
    if (!m_runtimePostProcessSettings) {
        m_runtimePostProcessSettings = std::make_unique<renderer::PostProcessSettings>();
    }
    return *m_runtimePostProcessSettings;
}

const renderer::PostProcessSettings* SceneRenderState::TryGetRuntimePostProcessSettings() const
{
    return m_runtimePostProcessSettings.get();
}

void SceneRenderState::SetRuntimePostProcessSettings(const renderer::PostProcessSettings& settings)
{
    if (!m_runtimePostProcessSettings) {
        m_runtimePostProcessSettings = std::make_unique<renderer::PostProcessSettings>(settings);
    }
    else {
        *m_runtimePostProcessSettings = settings;
    }
}

void SceneRenderState::ClearRuntimePostProcessSettings()
{
    m_runtimePostProcessSettings.reset();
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

void SceneRenderState::QueueUserRenderPass(UserRenderPassDesc desc)
{
    m_userRenderPasses.push_back(std::move(desc));
}

void SceneRenderState::ClearUserRenderPasses()
{
    m_userRenderPasses.clear();
}

const std::vector<UserRenderPassDesc>& SceneRenderState::GetUserRenderPasses() const
{
    return m_userRenderPasses;
}

void SceneRenderState::QueueScriptDebugDraw(ScriptDebugDrawCommand command)
{
    // 発行フレームを記録して、duration=0 の描画も同一フレーム内の複数ビューに表示する。
    command.frameCreated = Time::frameCount;
    m_scriptDebugDrawCommands.push_back(command);
}

void SceneRenderState::TickScriptDebugDrawCommands(float dt)
{
    const uint64_t currentFrame = Time::frameCount;
    if (m_lastScriptDebugDrawTickFrame == currentFrame) {
        return;
    }

    // 発行済みのコマンドだけ残り時間を減らし、期限切れを取り除く。
    m_lastScriptDebugDrawTickFrame = currentFrame;
    for (auto& command : m_scriptDebugDrawCommands) {
        if (command.frameCreated < currentFrame) {
            command.duration -= dt;
        }
    }

    m_scriptDebugDrawCommands.erase(
        std::remove_if(m_scriptDebugDrawCommands.begin(), m_scriptDebugDrawCommands.end(),
            [currentFrame](const ScriptDebugDrawCommand& command) {
                return command.frameCreated < currentFrame && command.duration <= 0.0f;
            }),
        m_scriptDebugDrawCommands.end());
}

const std::vector<ScriptDebugDrawCommand>& SceneRenderState::GetScriptDebugDrawCommands() const
{
    return m_scriptDebugDrawCommands;
}

} // namespace fbzz::scene
