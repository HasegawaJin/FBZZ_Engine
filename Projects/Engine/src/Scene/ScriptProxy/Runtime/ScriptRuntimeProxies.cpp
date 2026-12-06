/// @file    ScriptRuntimeProxies.cpp
/// @brief   Runtime 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptDisplayProxy.hpp>
#include <Engine/Scene/ScriptProxy/Runtime/ScriptTimeProxy.hpp>
#include <Engine/Core/Platform/Application.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Input/Input.hpp>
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
#include <Core/Logger/Logger.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;

float ScriptTimeProxy::DeltaTime() const { return fbzz::Time::deltaTime; }

float ScriptTimeProxy::FixedDeltaTime() const { return fbzz::Time::fixedDeltaTime; }


DisplayResolution ScriptDisplayProxy::GetMonitorSize() const
{
    DisplayResolution size;
    core::Application::Get().GetWindow().GetMonitorSize(size.width, size.height);
    return size;
}


std::vector<DisplayResolution> ScriptDisplayProxy::EnumResolutions() const
{
    const auto modes = core::Application::Get().GetWindow().EnumerateResolutions();
    std::vector<DisplayResolution> out;
    out.reserve(modes.size());
    for (const auto& [width, height] : modes) {
        out.push_back(DisplayResolution{ width, height });
    }
    return out;
}


/// @name スクリプトの描画操作
/// @brief 触る先は「実行中の RenderSettings」。Editor では Play 中しか登録されないので、
/// @brief 編集中に呼ばれた場合は静かに何もしない (ProjectSettings.toml を汚さないため)。

} // namespace fbzz::scene
