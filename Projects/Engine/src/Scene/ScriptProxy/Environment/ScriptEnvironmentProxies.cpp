/// @file    ScriptEnvironmentProxies.cpp
/// @brief   Environment 領域の Script 転送と関連する内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include "../ScriptProxyCommon.hpp"
#include <Engine/Scene/Water/WaterInteraction.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Environment/ScriptFlowFieldProxy.hpp>
#include <Engine/Scene/ScriptProxy/Environment/ScriptTerrainProxy.hpp>
#include <Engine/Scene/ScriptProxy/Environment/ScriptWaterProxy.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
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
#include <Engine/Scene/Systems/Water/WaterSystem.hpp>
#include <Engine/Scene/Water/WaterInteraction.hpp>
namespace fbzz::scene {
using namespace script_proxy_detail;
namespace {

WaterComponent* SelfWater(const Script* script)
{
    return SelfComponent<WaterComponent>(script);
}

/// @brief 有効な共有水面を解決し、共有水面がなければ要求元のコンポーネントを使う。
/// @param[in] script 呼び出し元。所属する GameObject が WaterComponent を所有する。
/// @param[in,out] sceneContext スクリプト実行中の Scene。共有水面の照会用データを準備する。null なら自水面を使う。
/// @param[out] water 単独の水面またはゾーンを所有するコンポーネントを受け取る。
/// @param[out] object 解決した水面の GameObject を受け取る。
/// @return 要求元のコンポーネントまたは解決先の水面が存在しなければ false。

bool ResolveScriptWaterSurface(Script* script, Scene* sceneContext, WaterComponent*& water, GameObject*& object)
{
    water = SelfWater(script);
    object = script ? ScriptProxyFor<ScriptSceneProxy>(script).Self() : nullptr;
    if (!water || !object) {
        return false;
    }
    if (!sceneContext) {
        return true;
    }

    Scene& scene = *sceneContext;
    const EntityID requestedId = object->GetID();
    PrepareWaterSceneSurfaces(scene);
    const WaterComponent* requestedWater = scene.GetComponent<WaterComponent>(requestedId);
    water = ResolveWaterZoneOwner(scene, requestedId);
    if (!water) {
        return false;
    }
    const EntityID surfaceId = requestedWater && requestedWater->zoneOwner.IsValid()
        ? requestedWater->zoneOwner : requestedId;
    object = scene.GetGameObject(surfaceId);
    return object != nullptr;
}


TerrainComponent* SelfTerrain(const Script* script)
{
    return SelfComponent<TerrainComponent>(script);
}


FlowFieldSettings* SelfPrimaryForce(const Script* script)
{
    auto* field = SelfComponent<FlowField>(script);
    if (field == nullptr || field->forces.empty()) {
        return nullptr;
    }
    return &field->forces.front();
}


}
float ScriptWaterProxy::GetSurfaceHeightWorld(float worldX, float worldZ, float time) const
{
    if (!script || !script->m_scene) {
        return 0.0f;
    }
    WaterComponent* surfaceWater = nullptr;
    GameObject* surfaceObject = nullptr;
    if (!ResolveScriptWaterSurface(script, script->m_scene, surfaceWater, surfaceObject)) {
        return 0.0f;
    }
    const auto& transform = surfaceObject->transform;
    WaterSurfaceHeightSample sample;
    if (!TrySampleWaterSurfaceHeightWorld(*surfaceWater, transform,
            {worldX, transform.worldPosition.y, worldZ}, time, sample)) {
        return 0.0f;
    }
    return sample.position.y;
}


float ScriptWaterProxy::GetSurfaceHeightLocal(float localX, float localZ, float time) const
{
    if (!script || !script->m_scene) {
        return 0.0f;
    }
    // ローカル XZ は呼び出し元 GameObject でワールド化し、高さの基準も呼び出し元のワールド Y とする。波の位相はワールド XZ で評価する。
    WaterComponent* surfaceWater = nullptr;
    GameObject* surfaceObject = nullptr;
    if (!ResolveScriptWaterSurface(script, script->m_scene, surfaceWater, surfaceObject)) {
        return 0.0f;
    }
    const auto& requestedTransform = script->m_gameObject->transform;
    const auto& surfaceTransform = surfaceObject->transform;
    const math::Vector3 world = requestedTransform.worldPosition
        + requestedTransform.worldRotation * math::Vector3{
            localX * requestedTransform.worldScale.x, 0.0f,
            localZ * requestedTransform.worldScale.z };
    WaterSurfaceHeightSample sample;
    if (!TrySampleWaterSurfaceHeightWorld(*surfaceWater, surfaceTransform,
            {world.x, surfaceTransform.worldPosition.y, world.z}, time, sample)) {
        return 0.0f;
    }
    return static_cast<float>(static_cast<double>(surfaceTransform.worldPosition.y)
        - static_cast<double>(requestedTransform.worldPosition.y) + sample.displacement);
}


void ScriptWaterProxy::SetWaveAmplitudeScale(float scale) const
{
    if (auto* wc = SelfWater(script)) {
        wc->waveAmplitudeScale = scale < 0.0f ? 0.0f : scale;
    }
}


void ScriptWaterProxy::AddRipple(const math::Vector3& worldPos, float strength) const
{
    WaterComponent* surfaceWater = nullptr;
    GameObject* surfaceObject = nullptr;
    if (!ResolveScriptWaterSurface(script, script ? script->m_scene : nullptr, surfaceWater, surfaceObject)) {
        return;
    }
    EmitWaterRipple(*surfaceWater, surfaceObject->transform, worldPos, strength);
}


void ScriptWaterProxy::Splash(const math::Vector3& worldPos, float intensity) const
{
    const float clamped = intensity < 0.0f ? 0.0f : (intensity > 1.0f ? 1.0f : intensity);
    WaterComponent* surfaceWater = nullptr;
    GameObject* surfaceObject = nullptr;
    if (!ResolveScriptWaterSurface(script, script ? script->m_scene : nullptr, surfaceWater, surfaceObject)) {
        return;
    }
    EmitWaterRipple(*surfaceWater, surfaceObject->transform, worldPos, 0.3f + 0.7f * clamped);
    QueueWaterSplash(*script->m_scene, surfaceObject->GetID(), worldPos, clamped);
}


bool ScriptTerrainProxy::TryGetSurfaceWorld(float worldX, float worldZ, math::Vector3& position, math::Vector3& normal) const
{
    const auto* terrain = SelfTerrain(script);
    if (!terrain || !script || !script->m_gameObject) {
        return false;
    }
    TerrainSurfaceSample sample;
    if (!TrySampleTerrainWorld(*terrain, script->m_gameObject->transform, worldX, worldZ, sample)) {
        return false;
    }
    position = sample.position;
    normal = sample.normal;
    return true;
}


namespace {

/// @brief Terrain の床・天井の問い合わせ条件。
struct TerrainQuery {
    const math::Vector3& reference; ///< 基準点。
    float maxDistance; ///< 基準点からの最大距離 [ワールド m]。
};

/// @brief 自身の Terrain から床または天井を 1 つ取り出し、位置と法線へ書く。
/// @param[in] sampler 床か天井を取り出す関数 (TrySampleTerrainFloorWorld / TrySampleTerrainCeilingWorld)。
/// @param[in] terrain 対象の Terrain。
/// @param[in] transform Terrain の Transform。
/// @param[in] query 基準点と、基準点からの最大距離。
/// @param[out] position 見つかった位置。失敗時は未変更。
/// @param[out] normal 見つかった法線。失敗時は未変更。
/// @return 見つかれば true。
bool SampleSelfTerrain(bool (*sampler)(const TerrainComponent&, const Transform&, const math::Vector3&, float, TerrainSurfaceSample&),
    const TerrainComponent& terrain, const Transform& transform, const TerrainQuery& query,
    math::Vector3& position, math::Vector3& normal)
{
    TerrainSurfaceSample sample;
    if (!sampler(terrain, transform, query.reference, query.maxDistance, sample)) {
        return false;
    }
    position = sample.position;
    normal = sample.normal;
    return true;
}

} // namespace

bool ScriptTerrainProxy::TryGetFloorWorld(const math::Vector3& reference, float maxDistance,
    math::Vector3& position, math::Vector3& normal) const
{
    const auto* terrain = SelfTerrain(script);
    if (!terrain || !script || !script->m_gameObject) {
        return false;
    }
    return SampleSelfTerrain(TrySampleTerrainFloorWorld, *terrain, script->m_gameObject->transform, {reference, maxDistance}, position, normal);
}

bool ScriptTerrainProxy::TryGetCeilingWorld(const math::Vector3& reference, float maxDistance,
    math::Vector3& position, math::Vector3& normal) const
{
    const auto* terrain = SelfTerrain(script);
    if (!terrain || !script || !script->m_gameObject) {
        return false;
    }
    return SampleSelfTerrain(TrySampleTerrainCeilingWorld, *terrain, script->m_gameObject->transform, {reference, maxDistance}, position, normal);
}


/// @brief スクリプトから流れ場を操作する。

void ScriptFlowFieldProxy::SetEnabled(bool enabled) const
{
    if (auto* force = SelfPrimaryForce(script)) {
        force->enabled = enabled;
    }
}

void ScriptFlowFieldProxy::SetType(ScriptFlowFieldType type) const
{
    if (auto* force = SelfPrimaryForce(script)) {
        // Baked (6) はスクリプトからは選べない。速度場 PNG のパスが要るのでコンポーネント側で組む。
        const int value = std::clamp(static_cast<int>(type), 0,
                                     static_cast<int>(FlowFieldType::Curl));
        force->fieldType = static_cast<FlowFieldType>(value);
    }
}

void ScriptFlowFieldProxy::SetSpeed(float speed) const
{
    if (auto* force = SelfPrimaryForce(script)) {
        force->strength = speed;
    }
}

void ScriptFlowFieldProxy::SetRadius(float radius, float falloffPower) const
{
    if (auto* force = SelfPrimaryForce(script)) {
        force->radius = radius;
        force->falloffPower = (std::max)(falloffPower, 0.01f);
    }
}

void ScriptFlowFieldProxy::SetDirection(const math::Vector3& direction) const
{
    if (auto* force = SelfPrimaryForce(script)) {
        force->direction = direction;
    }
}

void ScriptFlowFieldProxy::SetTurbulence(float frequency, float speed) const
{
    if (auto* force = SelfPrimaryForce(script)) {
        force->noiseFrequency = (std::max)(frequency, 0.0f);
        force->noiseSpeed = speed;
    }
}

void ScriptFlowFieldProxy::SetChannels(uint32_t channels) const
{
    // チャンネルは «この場が誰に効くか» で、束ねた流れで分ける意味が無いので全部へ配る。
    if (auto* field = SelfComponent<FlowField>(script))
        for (auto& force : field->forces) {
            force.channels = channels;
        }
}

}
