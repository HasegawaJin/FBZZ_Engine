/// @file    ScriptSceneProxy.cpp
/// @brief   Scene / GameObject 操作の Script 転送。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Scene/ScriptSceneProxy.hpp>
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
                best = sample;
                bestOwner = owner;
                found = true;
            }
        }
    }
    if (!found) {
        return false;
    }
    position = best.position;
    normal = best.normal;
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
                best = sample;
                bestOwner = owner;
                found = true;
            }
        }
    }
    if (!found) {
        return false;
    }
    position = best.position;
    normal = best.normal;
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

}
