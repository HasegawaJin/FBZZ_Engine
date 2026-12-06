/// @file    ScriptSceneProxies.cpp
/// @brief   Scene 領域の Script 転送と関連する内部ヘルパー。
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
#include <Engine/Scene/References/EntityRef.hpp>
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

GameObject* ScriptSceneProxy::Self() const
{
    return script ? script->m_gameObject : nullptr;
}


GameObject* ScriptSceneProxy::GetGameObject(EntityID id) const
{
    return script && script->m_scene ? script->m_scene->GetGameObject(id) : nullptr;
}


GameObject* ScriptSceneProxy::GetMainCameraObject() const
{
    if (!script || !script->m_scene) {
        return nullptr;
    }
    for (auto& go : script->m_scene->GameObjects()) {
        if (!go.activeInHierarchy()) {
            continue;
        }
        auto* camera = go.GetComponent<CameraComponent>();
        if (camera && camera->enabled && camera->isMain) {
            return &go;
        }
    }
    return nullptr;
}


bool ScriptSceneProxy::IsActiveAndEnabled() const
{
    // Unity の isActiveAndEnabled と同じく、親 GameObject の無効化も実効状態へ反映する。
    return script && script->m_scene && !script->m_scene->IsExecutionParked() && script->m_gameObject && script->m_gameObject->activeInHierarchy()
        && script->IsContextEnabled();
}


bool ScriptSceneProxy::TryGetTerrainFloorAt(const math::Vector3& reference, float maxDistance,
    math::Vector3& position, math::Vector3& normal) const
{
    FBZZ_PROFILE_SCOPE("ScriptTerrain::Floor");
    if (!script || !script->m_scene) {
        return false;
    }
    bool found = false;
    TerrainSurfaceSample best;
    GameObject* bestOwner = nullptr;
    // コンポーネントの密な格納順は削除や並べ替えで変わる。同じ高さの候補だけシーンの従来の順序で比較する。
    const auto earlierInScene = [&](GameObject* candidate) {
        for (auto& object : script->m_scene->GameObjects()) {
            if (&object == candidate) {
                return true;
            }
            if (&object == bestOwner) {
                return false;
            }
        }
        return false;
    };
    for (EntityID id : script->m_scene->GetEntities<TerrainComponent>()) {
        GameObject* owner = script->m_scene->GetGameObject(id);
        const auto* terrain = script->m_scene->GetComponent<TerrainComponent>(id);
        if (!terrain || !terrain->enabled || !owner) {
            continue;
        }
        if (owner->activeInHierarchy()) {
            TerrainSurfaceSample sample;
            if (TrySampleTerrainFloorWorld(*terrain, owner->transform, reference, maxDistance, sample)
                && (!found || sample.position.y > best.position.y
                    || (sample.position.y == best.position.y && earlierInScene(owner)))) {
                best = sample; bestOwner = owner; found = true;
            }
        }
    }
    if (!found) {
        return false;
    }
    position = best.position; normal = best.normal;
    return true;
}

bool ScriptSceneProxy::TryGetTerrainCeilingAt(const math::Vector3& reference, float maxDistance,
    math::Vector3& position, math::Vector3& normal) const
{
    FBZZ_PROFILE_SCOPE("ScriptTerrain::Ceiling");
    if (!script || !script->m_scene) {
        return false;
    }
    bool found = false;
    TerrainSurfaceSample best;
    GameObject* bestOwner = nullptr;
    // コンポーネントの密な格納順は削除や並べ替えで変わる。同じ高さの候補だけシーンの従来の順序で比較する。
    const auto earlierInScene = [&](GameObject* candidate) {
        for (auto& object : script->m_scene->GameObjects()) {
            if (&object == candidate) {
                return true;
            }
            if (&object == bestOwner) {
                return false;
            }
        }
        return false;
    };
    for (EntityID id : script->m_scene->GetEntities<TerrainComponent>()) {
        GameObject* owner = script->m_scene->GetGameObject(id);
        const auto* terrain = script->m_scene->GetComponent<TerrainComponent>(id);
        if (!terrain || !terrain->enabled || !owner) {
            continue;
        }
        if (owner->activeInHierarchy()) {
            TerrainSurfaceSample sample;
            if (TrySampleTerrainCeilingWorld(*terrain, owner->transform, reference, maxDistance, sample)
                && (!found || sample.position.y < best.position.y
                    || (sample.position.y == best.position.y && earlierInScene(owner)))) {
                best = sample; bestOwner = owner; found = true;
            }
        }
    }
    if (!found) {
        return false;
    }
    position = best.position; normal = best.normal;
    return true;
}


GameObject* EntityRef::Resolve(const ScriptSceneProxy& scene) const
{
    return scene.ResolveReference(*this);
}


GameObject* EntityRef::Resolve(Scene& scene) const
{
    const uint64_t currentGeneration = scene.GetRenderSceneGeneration();
    if (guid.empty()) {
        if (sceneGeneration != 0 && sceneGeneration != currentGeneration) {
            id = EntityID::INVALID;
            sceneGeneration = currentGeneration;
            return nullptr;
        }
        GameObject* object = id.IsValid() ? scene.GetGameObject(id) : nullptr;
        id = object ? object->GetID() : EntityID::INVALID;
        sceneGeneration = currentGeneration;
        if (object) {
            guid = object->instanceId;
        }
        return object;
    }
    GameObject* object = sceneGeneration == currentGeneration && id.IsValid()
        ? scene.GetGameObject(id) : nullptr;
    if (!object || object->instanceId != guid) {
        object = scene.FindByGuid(guid);
    }
    id = object ? object->GetID() : EntityID::INVALID;
    sceneGeneration = currentGeneration;
    return object;
}


GameObject* ScriptSceneProxy::ResolveReference(const EntityRef& reference) const
{
    return script && script->m_scene ? reference.Resolve(*script->m_scene) : nullptr;
}

/// @brief スクリプトから流れ場を操作する。
/// @brief 場は «1 本» から «リスト» になった。スクリプト API は 1 本を触る形のままで、
/// @brief 対象は **先頭の流れ**。
/// @note 先頭なのは、このプロキシを使うスクリプトが «この GameObject の流れ» を 1 つだと
/// @note 思って書かれているため。黙って全部へ配ると、流れだけ強めたつもりで乱れまで動く。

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

/// @name セーブデータと設定の共通操作
/// @brief util::SaveStore へそのまま転送する。スクリプトに Engine 実装を include させないための層。
/// @brief save と config の違いは Store() が返すストアだけなので、実装はここ 1 つに閉じる。


}
