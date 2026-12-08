/// @file    ScriptInputProxy.cpp
/// @brief   Input 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Input/ScriptInputProxy.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Input/Gamepad.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <limits>
#include <type_traits>
#include <string_view>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
namespace fbzz::scene {
namespace {

/// @brief pad = -1 を「接続中の最初のパッド」へ解決する。
/// @brief 1 台も接続されていない場合は 0 を返す (未接続スロットへの問い合わせは false / 0)。
int ResolveScriptPad(int pad)
{
    if (pad >= 0) {
        return pad;
    }
    const int first = input::Gamepad::GetFirstConnectedPad();
    return first >= 0 ? first : 0;
}

} // namespace
bool ScriptInputProxy::GetKey(input::KeyCode key) const
{
    return input::Input::GameKeyHeld(key);
}

bool ScriptInputProxy::GetKeyDown(input::KeyCode key) const
{
    return input::Input::GameKeyDown(key);
}

bool ScriptInputProxy::GetKeyUp(input::KeyCode key) const
{
    return input::Input::GameKeyUp(key);
}

void ScriptInputProxy::SetVibration(float lowFrequency, float highFrequency,
                                    float durationSeconds, int pad) const
{
    if (!core::Cursor::CanReadGameInput()) {
        return;
    }
    input::Gamepad::SetVibration(lowFrequency, highFrequency, durationSeconds,
                                 ResolveScriptPad(pad));
}

void ScriptInputProxy::StopVibration(int pad) const
{
    input::Gamepad::StopVibration(ResolveScriptPad(pad));
}

} // namespace fbzz::scene
