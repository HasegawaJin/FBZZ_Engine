/// @file    ScriptGameplayProxy.cpp
/// @brief   汎用 Component (Sprite / Line / Spline / カメラ演出 / Audio Mixer Send) の Script 転送。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Runtime/ScriptGameplayProxy.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Scripting/ScriptRuntime.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/UI/UIControls.hpp>
#include <Engine/Scene/Components/Audio/AudioSpatialComponents.hpp>
#include <Engine/Reflection/References/EntityRef.hpp>
#include <Physics/World/World.hpp>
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
#include <Core/Profiler/ProfileScope.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;

bool ScriptGameplayProxy::SetSprite(std::string_view assetPath) const
{
    auto* component = SelfComponent<SpriteRendererComponent>(script);
    if (!component) {
        return false;
    }
    component->spritePath = std::string(assetPath);
    // 署名を潰して PresentationSystem に組み直させる。
    component->runtimeMesh.signature = 0;
    return true;
}


bool ScriptGameplayProxy::SetLine(const math::Vector3& start,
                                  const math::Vector3& end,
                                  bool worldSpace) const
{
    const math::Vector3 points[] = { start, end };
    return SetLinePoints(points, worldSpace);
}


bool ScriptGameplayProxy::SetLinePoints(std::span<const math::Vector3> points,
                                        bool worldSpace) const
{
    auto* component = SelfComponent<LineRendererComponent>(script);
    if (!component) {
        return false;
    }

    if (points.size() > MAX_CONTROL_POINT_BINDINGS
        || !std::all_of(points.begin(), points.end(), [](const math::Vector3& point) {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        })) {
        return false;
    }
    std::vector<math::Vector3> numericPoints(points.begin(), points.end());
    component->points = std::move(numericPoints);
    component->space = worldSpace ? LineSpace::World : LineSpace::Local;
    component->pointSourceMode = ControlPointSourceMode::INLINE;
    component->pointRuntimeMode = ControlPointRuntimeMode::LIVE;
    // ordered snapshot が点列と空間を比較するため、cache の明示無効化は不要。
    return true;
}


bool ScriptGameplayProxy::SetLineColors(const math::Vector4& startColor,
                                        const math::Vector4& endColor) const
{
    auto* component = SelfComponent<LineRendererComponent>(script);
    if (!component) {
        return false;
    }
    component->startColor = startColor;
    component->endColor = endColor;
    return true;
}


bool ScriptGameplayProxy::SetLineWidth(float startWidth, float endWidth) const
{
    auto* component = SelfComponent<LineRendererComponent>(script);
    if (!component) {
        return false;
    }
    component->startWidth = startWidth;
    component->endWidth = endWidth;
    return true;
}


bool ScriptGameplayProxy::PlaySpline(bool restart) const
{
    auto* component = SelfComponent<SplineFollowerComponent>(script);
    if (!component) {
        return false;
    }
    if (restart) {
        component->normalizedPosition = component->reverse ? 1.0f : 0.0f;
    }
    component->playing = true;
    return true;
}


bool ScriptGameplayProxy::PauseSpline() const
{
    auto* component = SelfComponent<SplineFollowerComponent>(script);
    if (!component) {
        return false;
    }
    component->playing = false;
    return true;
}


bool ScriptGameplayProxy::SetSplinePosition(float normalizedPosition) const
{
    auto* component = SelfComponent<SplineFollowerComponent>(script);
    if (!component) {
        return false;
    }
    component->normalizedPosition = std::clamp(normalizedPosition, 0.0f, 1.0f);
    return true;
}


bool ScriptGameplayProxy::StartCameraShake(float amplitude, float duration, int seed) const
{
    auto* component = SelfComponent<CameraShakeComponent>(script);
    if (!component) {
        return false;
    }
    component->amplitude = (std::max)(amplitude, 0.0f);
    component->duration = (std::max)(duration, 0.0f);
    component->seed = seed;
    component->elapsed = 0.0f;
    component->playing = true;
    return true;
}


bool ScriptGameplayProxy::SetVirtualCameraPriority(int priority) const
{
    auto* component = SelfComponent<VirtualCameraComponent>(script);
    if (!component) {
        return false;
    }
    component->priority = priority;
    return true;
}


bool ScriptGameplayProxy::SetAudioMixerSend(std::string_view busName, float level) const
{
    auto* component = SelfComponent<AudioMixerSendComponent>(script);
    if (!component || busName.empty()) {
        return false;
    }
    component->busName = std::string(busName);
    component->sendLevel = std::clamp(level, 0.0f, 1.0f);
    return true;
}

}
