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
    // 親 GameObject の無効化も実効状態へ反映する。
    return script && script->m_scene && !script->m_scene->IsExecutionParked() && script->m_gameObject && script->m_gameObject->activeInHierarchy()
        && script->IsContextEnabled();
}


namespace {

/// @brief 1 つの Terrain から床または天井の候補を取り出す関数の型。
using TerrainSurfaceSampler = bool (*)(const TerrainComponent&, const Transform&, const math::Vector3&, float, TerrainSurfaceSample&);

/// @brief Terrain の床・天井の問い合わせ条件。
struct TerrainQuery {
    const math::Vector3& reference; ///< 基準点。
    float maxDistance; ///< 基準点からの最大距離 [ワールド m]。
};

/// @brief Scene 内のすべての有効な Terrain から、床 (最も高い面) または天井 (最も低い面) を探す。
/// @param[in] scene 探す Scene。
/// @param[in] sampler 1 つの Terrain から候補を取り出す関数 (床か天井)。
/// @param[in] pickHighest 最も高い候補を選ぶなら true (床)、最も低い候補を選ぶなら false (天井)。
/// @param[in] query 基準点と、基準点からの最大距離。
/// @param[out] position 見つかった位置。失敗時は未変更。
/// @param[out] normal 見つかった法線。失敗時は未変更。
/// @return 見つかれば true。
bool FindTerrainSurface(Scene& scene, TerrainSurfaceSampler sampler, bool pickHighest, const TerrainQuery& query,
    math::Vector3& position, math::Vector3& normal)
{
    bool found = false;
    TerrainSurfaceSample best;
    GameObject* bestOwner = nullptr;
    // コンポーネントの密な格納順は削除や並べ替えで変わる。同じ高さの候補だけシーンの従来の順序で比較する。
    const auto earlierInScene = [&](GameObject* candidate) {
        for (auto& object : scene.GameObjects()) {
            if (&object == candidate) {
                return true;
            }
            if (&object == bestOwner) {
                return false;
            }
        }
        return false;
    };
    const auto isBetter = [&](const TerrainSurfaceSample& sample) {
        return pickHighest ? sample.position.y > best.position.y : sample.position.y < best.position.y;
    };
    for (EntityID id : scene.GetEntities<TerrainComponent>()) {
        GameObject* owner = scene.GetGameObject(id);
        const auto* terrain = scene.GetComponent<TerrainComponent>(id);
        if (!terrain || !terrain->enabled || !owner) {
            continue;
        }
        if (owner->activeInHierarchy()) {
            TerrainSurfaceSample sample;
            if (sampler(*terrain, owner->transform, query.reference, query.maxDistance, sample)
                && (!found || isBetter(sample)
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

} // namespace

bool ScriptSceneProxy::TryGetTerrainFloorAt(const math::Vector3& reference, float maxDistance,
    math::Vector3& position, math::Vector3& normal) const
{
    FBZZ_PROFILE_SCOPE("ScriptTerrain::Floor");
    if (!script || !script->m_scene) {
        return false;
    }
    return FindTerrainSurface(*script->m_scene, TrySampleTerrainFloorWorld, true, {reference, maxDistance}, position, normal);
}

bool ScriptSceneProxy::TryGetTerrainCeilingAt(const math::Vector3& reference, float maxDistance,
    math::Vector3& position, math::Vector3& normal) const
{
    FBZZ_PROFILE_SCOPE("ScriptTerrain::Ceiling");
    if (!script || !script->m_scene) {
        return false;
    }
    return FindTerrainSurface(*script->m_scene, TrySampleTerrainCeilingWorld, false, {reference, maxDistance}, position, normal);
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
