/// @file    SceneDocumentMigration.cpp
/// @brief   旧形式のシーン / プレハブ / .vfx の TOML 文書を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Engine/Scene/Serialization/SceneDocumentMigration.hpp>

#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterDocumentMigration.hpp>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::scene {
namespace {

/// @brief 旧形式が書かれた当時の既定値と換算係数。現行の既定値とは切り離して固定する。
constexpr float kOldDefaultStrength = 5.0f;
constexpr float kOldDefaultRadius = 5.0f;
constexpr float kOldDefaultNoiseSpeed = 1.0f;
constexpr int kTypeUniform = 0;
constexpr int kTypeCurl = 4;
constexpr int kTypeLegacyDrag = 5;

/// @brief 旧 strength [m/s^2] を流速 [m/s] へ写す係数 (1 / 当時の既定の結合係数 5.0 [1/s])。
/// @note 導出: 旧式は静止粒子に対し dv = a·dt、新式は dv = (v_flow − 0)·k·dt。等置して v_flow = a / k。
constexpr float kAccelerationToFlowSpeed = 1.0f / 5.0f;

/// @brief WindZoneComponent の既定値 (キーが無いときの当時の意味)。
constexpr float kOldWindDefaultStrength = 1.0f;
constexpr float kOldWindDefaultTurbulence = 0.0f;
constexpr float kOldWindDefaultPulseFrequency = 1.0f;

float GetFloat(const toml::table& table, const char* key, float fallback)
{
    return static_cast<float>(table[key].value_or(static_cast<double>(fallback)));
}

int GetInt(const toml::table& table, const char* key, int fallback)
{
    return static_cast<int>(table[key].value_or(static_cast<std::int64_t>(fallback)));
}

/// @brief 3 要素の配列を取り出す。無ければ (x, y, z) の既定値を持つ配列を返す。
toml::array GetVec3Array(const toml::table& table, const char* key, float x, float y, float z)
{
    if (const auto* array = table[key].as_array(); array != nullptr && array->size() >= 3) {
        return *array;
    }
    return toml::array{ x, y, z };
}

toml::table* GameObjectTable(toml::node& node)
{
    return node.as_table();
}

/// @brief ForceField / ParticleForceField / フラット形式の 1 本を FlowField の forces へ組み直す。
/// @note strength は加速度 [m/s^2] から流速 [m/s] へ換算する。Drag は «空間の性質» ではなく結合係数だったので捨てる
/// @note (シーンの場には結合係数の置き場が無い。エミッター内蔵の Drag は ParticleEmitter 側の移行が flowCoupling へ写す)。
toml::array ConvertLegacyForces(const toml::table& legacyComponent)
{
    toml::array converted;
    const auto convertOne = [&converted](const toml::table& source) {
        if (GetInt(source, "fieldType", kTypeUniform) == kTypeLegacyDrag) {
            return;
        }
        toml::table force = source;
        force.insert_or_assign("strength", GetFloat(source, "strength", kOldDefaultStrength)
                                               * kAccelerationToFlowSpeed);
        converted.push_back(std::move(force));
    };

    if (const auto* forces = legacyComponent["forces"].as_array()) {
        for (const auto& node : *forces) {
            if (const auto* item = node.as_table()) {
                convertOne(*item);
            }
        }
    } else {
        // 場が 1 本だった頃のフラット形式。力 1 本ぶんのキーが直下に並ぶ。
        convertOne(legacyComponent);
    }
    return converted;
}

/// @brief 1 つの GameObject の流れの場を現行の FlowField へ揃える。
bool MigrateFlowFieldComponent(toml::table& object)
{
    bool changed = false;
    // 現行の FlowField に残った廃止型 (Drag) は流れではない。単位は現行なので換算せず取り除く。
    if (auto* forces = object["FlowField"]["forces"].as_array()) {
        for (std::size_t index = forces->size(); index-- > 0;) {
            const auto* force = (*forces)[index].as_table();
            if (force != nullptr && GetInt(*force, "fieldType", kTypeUniform) == kTypeLegacyDrag) {
                forces->erase(std::next(forces->cbegin(), static_cast<std::ptrdiff_t>(index)));
                changed = true;
            }
        }
    }

    const bool hasLegacy = object.contains("ForceField") || object.contains("ParticleForceField");
    if (!hasLegacy) {
        return changed;
    }
    // 現行の FlowField があれば旧キーは読まれていなかった。旧キーだけを捨てる。
    if (!object.contains("FlowField")) {
        const toml::table* legacy = object["ForceField"].as_table();
        if (legacy == nullptr) {
            legacy = object["ParticleForceField"].as_table();
        }
        if (legacy != nullptr) {
            toml::array forces = ConvertLegacyForces(*legacy);
            if (!forces.empty()) {
                toml::table component;
                component.insert("forces", std::move(forces));
                object.insert("FlowField", std::move(component));
            }
        }
    }
    object.erase("ForceField");
    object.erase("ParticleForceField");
    return true;
}

/// @brief [environment] の wind* キーを書く。
void WriteEnvironment(toml::table& document, bool enabled, toml::array direction,
                      float speed, float turbulence, float pulseFrequency)
{
    auto* environment = document["environment"].as_table();
    if (environment == nullptr) {
        document.insert_or_assign("environment", toml::table{});
        environment = document["environment"].as_table();
    }
    environment->insert_or_assign("windEnabled", enabled);
    environment->insert_or_assign("windDirection", std::move(direction));
    environment->insert_or_assign("windSpeed", speed);
    environment->insert_or_assign("windTurbulence", turbulence);
    environment->insert_or_assign("windPulseFrequency", pulseFrequency);
}

/// @brief 廃止した WindZoneComponent を [environment] へ移す。
/// @note 環境風は GameObject ではなくシーン設定になった。GameObject の並び順で «どれが環境風か» が決まる状態を
/// @note やめるのが目的なので、場としては残さない。無効 (enabled = false) の風は何も書かない。
bool MigrateWindZoneComponent(toml::table& document, toml::table& object, const std::string& objectName)
{
    const auto* wind = object["WindZoneComponent"].as_table();
    if (wind == nullptr) {
        return false;
    }
    if ((*wind)["enabled"].value_or(true)) {
        WriteEnvironment(document, true, GetVec3Array(*wind, "direction", 0.7071f, 0.0f, 0.7071f),
                         GetFloat(*wind, "strength", kOldWindDefaultStrength) * kAccelerationToFlowSpeed,
                         GetFloat(*wind, "turbulence", kOldWindDefaultTurbulence) * kAccelerationToFlowSpeed,
                         GetFloat(*wind, "pulseFrequency", kOldWindDefaultPulseFrequency));
        FBZZ_LOG_INFO("SceneMigration: moved WindZoneComponent [%s] to [environment]", objectName.c_str());
    }
    object.erase("WindZoneComponent");
    return true;
}

/// @brief [environment] を持たないシーンの «半径 0 の Uniform (+ Curl)» (旧 «環境風» の書き方) を [environment] へ移す。
/// @note 残したままにすると環境流と局所の場で二重に掛かるので、写したら FlowField から取り除く。
/// @note 最初に見つかった 1 体だけを環境流とする。2 つ置いてあったシーンでは «GameObject の並び順で勝者が決まる»
/// @note 旧挙動をそのまま引き継ぐが、移行後は Inspector に 1 本だけ見えるので «沈黙» ではなくなる。
bool MigrateAmbientFlowFields(toml::table& document, toml::array& objects)
{
    for (auto& node : objects) {
        toml::table* object = GameObjectTable(node);
        if (object == nullptr) {
            continue;
        }
        auto* field = (*object)["FlowField"].as_table();
        auto* forces = field != nullptr ? (*field)["forces"].as_array() : nullptr;
        if (forces == nullptr) {
            continue;
        }

        // 添字で覚える。erase は要素を動かすので、ポインタで印を付けると移動後に別物を指す。
        std::size_t uniformIndex = forces->size();
        std::size_t curlIndex = forces->size();
        for (std::size_t index = 0; index < forces->size(); ++index) {
            const auto* force = (*forces)[index].as_table();
            if (force == nullptr || GetFloat(*force, "radius", kOldDefaultRadius) > 0.0f) {
                continue;
            }
            const int type = GetInt(*force, "fieldType", kTypeUniform);
            if (type == kTypeUniform && uniformIndex == forces->size()) {
                uniformIndex = index;
            } else if (type == kTypeCurl && curlIndex == forces->size()) {
                curlIndex = index;
            }
        }
        if (uniformIndex == forces->size()) {
            continue;
        }

        const toml::table& uniform = *(*forces)[uniformIndex].as_table();
        const bool hasCurl = curlIndex != forces->size();
        const toml::table* curl = hasCurl ? (*forces)[curlIndex].as_table() : nullptr;
        WriteEnvironment(document, uniform["enabled"].value_or(true),
                         GetVec3Array(uniform, "direction", 1.0f, 0.0f, 0.0f),
                         GetFloat(uniform, "strength", kOldDefaultStrength),
                         curl != nullptr ? GetFloat(*curl, "strength", kOldDefaultStrength) : 0.0f,
                         curl != nullptr ? GetFloat(*curl, "noiseSpeed", kOldDefaultNoiseSpeed) : 1.0f);

        // 後ろから消す。前から消すと残りの添字がずれる。
        if (hasCurl && curlIndex > uniformIndex) {
            forces->erase(std::next(forces->cbegin(), static_cast<std::ptrdiff_t>(curlIndex)));
            forces->erase(std::next(forces->cbegin(), static_cast<std::ptrdiff_t>(uniformIndex)));
        } else if (hasCurl) {
            forces->erase(std::next(forces->cbegin(), static_cast<std::ptrdiff_t>(uniformIndex)));
            forces->erase(std::next(forces->cbegin(), static_cast<std::ptrdiff_t>(curlIndex)));
        } else {
            forces->erase(std::next(forces->cbegin(), static_cast<std::ptrdiff_t>(uniformIndex)));
        }
        if (forces->empty()) {
            object->erase("FlowField");
        }
        FBZZ_LOG_INFO("SceneMigration: moved the radius-less flow to [environment]");
        return true;
    }
    return false;
}

/// @brief 現行の FlowField が廃止した型 (Drag) を持つか。
bool HasRetiredFlowType(const toml::table& object)
{
    const auto* forces = object["FlowField"]["forces"].as_array();
    if (forces == nullptr) {
        return false;
    }
    for (const auto& node : *forces) {
        if (const auto* force = node.as_table(); force != nullptr
            && GetInt(*force, "fieldType", kTypeUniform) == kTypeLegacyDrag) {
            return true;
        }
    }
    return false;
}

bool HasAmbientCandidate(const toml::array& objects)
{
    for (const auto& node : objects) {
        const auto* object = node.as_table();
        const auto* forces = object != nullptr ? (*object)["FlowField"]["forces"].as_array() : nullptr;
        if (forces == nullptr) {
            continue;
        }
        for (const auto& forceNode : *forces) {
            const auto* force = forceNode.as_table();
            if (force != nullptr && GetInt(*force, "fieldType", kTypeUniform) == kTypeUniform
                && GetFloat(*force, "radius", kOldDefaultRadius) <= 0.0f) {
                return true;
            }
        }
    }
    return false;
}

/// @brief 旧 LightComponent の type が持っていた種類名。添字が現行の整数値。
constexpr std::string_view kOldLightTypeNames[] = { "Directional", "Point", "Spot", "Area", "Sphere", "Tube" };

/// @brief 旧 transform のキーと、それが指す現行のキー。
constexpr std::pair<const char*, const char*> kOldTransformKeys[] = {
    { "localPosition", "position" }, { "localRotation", "rotation" }, { "localScale", "scale" } };

/// @brief 永続 ID を持たなかった頃のプレハブ GameObject へ、読み込みが振っていた ID の接頭辞。
/// @note 保存済みシーンの prefabSourceId がこの値を指しているので、値を変えると既存のインスタンスとの対応が切れる。
constexpr std::string_view kOldPrefabObjectIdPrefix = "legacy-prefab-object:";

/// @brief LightComponent の type が文字列 (手書き時代の書き方) か。
bool HasOldLightType(const toml::table& object)
{
    const auto* light = object["LightComponent"].as_table();
    return light != nullptr && (*light)["type"].is_string();
}

/// @brief 種類名の文字列を整数へ直す。未知の名前は 0 (Directional)。当時の読み込みと同じ。
bool MigrateLightComponent(toml::table& object)
{
    auto* light = object["LightComponent"].as_table();
    const auto* name = light != nullptr ? (*light)["type"].as_string() : nullptr;
    if (name == nullptr) {
        return false;
    }
    std::int64_t index = 0;
    for (std::size_t i = 0; i < std::size(kOldLightTypeNames); ++i) {
        if (kOldLightTypeNames[i] == name->get()) {
            index = static_cast<std::int64_t>(i);
            break;
        }
    }
    light->insert_or_assign("type", index);
    return true;
}

/// @brief transform に旧キー (localPosition / localRotation / localScale) があるか。
bool HasOldTransformKey(const toml::table& object)
{
    const auto* transform = object["transform"].as_table();
    if (transform == nullptr) {
        return false;
    }
    for (const auto& key : kOldTransformKeys) {
        if (transform->contains(key.first)) {
            return true;
        }
    }
    return false;
}

/// @brief 旧キーを現行のキーへ改名する。現行のキーが配列で既にあれば、そちらを残して旧キーだけを捨てる。
bool MigrateTransform(toml::table& object)
{
    auto* transform = object["transform"].as_table();
    if (transform == nullptr) {
        return false;
    }
    bool changed = false;
    for (const auto& key : kOldTransformKeys) {
        if (!transform->contains(key.first)) {
            continue;
        }
        if (!(*transform)[key.second].is_array()) {
            if (const auto* legacy = (*transform)[key.first].as_array()) {
                toml::array copy = *legacy;
                transform->insert_or_assign(key.second, std::move(copy));
            }
        }
        transform->erase(key.first);
        changed = true;
    }
    return changed;
}

/// @brief IK チェーンが旧形式か。参照のキーが無い、または互換用の GUID キーが残っている。
bool IKChainNeedsMigration(const toml::table& chain)
{
    return !chain.contains("targetReference") || !chain.contains("poleReference")
        || chain.contains("targetGuid") || chain.contains("poleGuid");
}

bool HasOldIKReference(const toml::table& object)
{
    const auto* chains = object["IKSolverComponent"]["chains"].as_array();
    if (chains == nullptr) {
        return false;
    }
    for (const auto& node : *chains) {
        const auto* chain = node.as_table();
        if (chain != nullptr && IKChainNeedsMigration(*chain)) {
            return true;
        }
    }
    return false;
}

/// @brief 文書内の GameObject を «名前 → instanceId» で引く表。名前が重複するものは空の ID にする (一意でないと決められない)。
std::unordered_map<std::string, std::string> UniqueIdsByName(const toml::array& objects)
{
    std::unordered_map<std::string, std::string> ids;
    for (const auto& node : objects) {
        const auto* object = node.as_table();
        if (object == nullptr) {
            continue;
        }
        const std::string name = (*object)["name"].value_or(std::string{ "GameObject" });
        const std::string id = (*object)["instanceId"].value_or(std::string{});
        const auto [entry, inserted] = ids.emplace(name, id);
        if (!inserted) {
            entry->second.clear();
        }
    }
    return ids;
}

/// @brief ターゲット (またはポール) 1 本の参照を、現行の «GUID だけの参照» へ組み直す。
/// @note 旧読み込みの優先順位と同じ: 参照のキー > 互換 GUID > 同じ文書内で一意な名前。決められなければ空 (未接続)。
void MigrateIKReference(toml::table& chain, const char* referenceKey, const char* guidKey, const char* nameKey,
                        const std::unordered_map<std::string, std::string>& idsByName)
{
    if (!chain.contains(referenceKey)) {
        std::string guid = chain[guidKey].value_or(std::string{});
        if (guid.empty()) {
            const std::string name = chain[nameKey].value_or(std::string{});
            const auto found = name.empty() ? idsByName.end() : idsByName.find(name);
            if (found != idsByName.end()) {
                guid = found->second;
            }
        }
        chain.insert_or_assign(referenceKey, std::move(guid));
    }
    chain.erase(guidKey);
}

bool MigrateIKSolverComponent(toml::table& object, const std::unordered_map<std::string, std::string>& idsByName)
{
    auto* chains = object["IKSolverComponent"]["chains"].as_array();
    if (chains == nullptr) {
        return false;
    }
    bool changed = false;
    for (auto& node : *chains) {
        auto* chain = node.as_table();
        if (chain == nullptr || !IKChainNeedsMigration(*chain)) {
            continue;
        }
        MigrateIKReference(*chain, "targetReference", "targetGuid", "targetName", idsByName);
        MigrateIKReference(*chain, "poleReference", "poleGuid", "poleName", idsByName);
        changed = true;
    }
    return changed;
}

/// @brief 親を名前でしか指さない (parent はあるが parentInstanceId が無い) GameObject があるか。
/// @note 現行形式は親を ID (parentInstanceId) だけで指す。名前は表示用に併記されるだけ。
bool HasNameOnlyParent(const toml::array& objects)
{
    for (const auto& node : objects) {
        const auto* object = node.as_table();
        if (object != nullptr && (*object)["parentInstanceId"].value_or(std::string{}).empty()
            && !(*object)["parent"].value_or(std::string{}).empty()) {
            return true;
        }
    }
    return false;
}

/// @brief 永続 ID の無い GameObject があるか。
bool HasObjectWithoutId(const toml::array& objects)
{
    for (const auto& node : objects) {
        const auto* object = node.as_table();
        if (object != nullptr && (*object)["instanceId"].value_or(std::string{}).empty()) {
            return true;
        }
    }
    return false;
}

/// @brief プレハブの GameObject へ永続 ID を与える。
/// @note 旧読み込みが振っていた値 (legacy-prefab-object:<配列の添字>) と同じにする。保存済みの prefabSourceId との対応を保つため。
bool MigratePrefabObjectIds(toml::array& objects)
{
    if (!HasObjectWithoutId(objects)) {
        return false;
    }
    std::unordered_set<std::string> usedIds;
    for (const auto& node : objects) {
        if (const auto* object = node.as_table()) {
            if (const std::string id = (*object)["instanceId"].value_or(std::string{}); !id.empty()) {
                usedIds.insert(id);
            }
        }
    }
    for (std::size_t index = 0; index < objects.size(); ++index) {
        auto* object = objects[index].as_table();
        if (object == nullptr || !(*object)["instanceId"].value_or(std::string{}).empty()) {
            continue;
        }
        std::string id = std::string(kOldPrefabObjectIdPrefix) + std::to_string(index);
        while (usedIds.contains(id)) {
            id += "_";
        }
        usedIds.insert(id);
        object->insert_or_assign("instanceId", std::move(id));
    }
    return true;
}

/// @brief 名前だけで指された親を、親の ID (parentInstanceId) で指し直す。シーン・プレハブ・断片のどれにも使う。
/// @note 名前が一意でない・文書に無い・親が instanceId を持たないときは決められないので書かない
/// @note (移行後も旧形式として残り、一括移行が失敗として報告する)。旧読み込み (SceneForest) も同じ条件で拒否していた。
bool MigrateNameOnlyParents(toml::array& objects)
{
    if (!HasNameOnlyParent(objects)) {
        return false;
    }
    bool changed = false;
    const auto idsByName = UniqueIdsByName(objects);
    for (auto& node : objects) {
        auto* object = node.as_table();
        if (object == nullptr || !(*object)["parentInstanceId"].value_or(std::string{}).empty()) {
            continue;
        }
        const std::string parentName = (*object)["parent"].value_or(std::string{});
        if (parentName.empty()) {
            continue;
        }
        const auto found = idsByName.find(parentName);
        if (found != idsByName.end() && !found->second.empty()) {
            object->insert_or_assign("parentInstanceId", found->second);
            changed = true;
        }
    }
    return changed;
}

} // namespace

bool SceneDocumentNeedsMigration(const toml::table& document, SceneDocumentKind kind)
{
    const auto* objects = document["gameobjects"].as_array();
    if (objects == nullptr) {
        return false;
    }
    if (kind == SceneDocumentKind::Scene && !document.contains("environment")
        && HasAmbientCandidate(*objects)) {
        return true;
    }
    for (const auto& node : *objects) {
        const auto* object = node.as_table();
        if (object == nullptr) {
            continue;
        }
        if (object->contains("ForceField") || object->contains("ParticleForceField")
            || object->contains("WindZoneComponent") || HasRetiredFlowType(*object)) {
            return true;
        }
        if (HasOldLightType(*object) || HasOldTransformKey(*object) || HasOldIKReference(*object)) {
            return true;
        }
        if (const auto* emitter = (*object)["ParticleEmitter"].as_table();
            emitter != nullptr && asset::ParticleEmitterDocumentNeedsMigration(*emitter)) {
            return true;
        }
    }
    return HasNameOnlyParent(*objects) || (kind == SceneDocumentKind::Prefab && HasObjectWithoutId(*objects));
}

bool MigrateSceneDocument(toml::table& document, SceneDocumentKind kind)
{
    auto* objects = document["gameobjects"].as_array();
    if (objects == nullptr) {
        return false;
    }
    const bool hadEnvironment = document.contains("environment");
    bool changed = false;

    // 永続 ID を先に確定する。IK の名前解決と親の指し直しはこの ID を使う。
    if (kind == SceneDocumentKind::Prefab) {
        changed |= MigratePrefabObjectIds(*objects);
    }
    changed |= MigrateNameOnlyParents(*objects);
    const auto idsByName = UniqueIdsByName(*objects);

    for (auto& node : *objects) {
        toml::table* object = GameObjectTable(node);
        if (object == nullptr) {
            continue;
        }
        if (auto* emitter = (*object)["ParticleEmitter"].as_table();
            emitter != nullptr && asset::ParticleEmitterDocumentNeedsMigration(*emitter)) {
            changed |= asset::MigrateParticleEmitterDocument(
                *emitter, asset::DetectParticleEmitterDocumentVersion(*emitter));
        }
        changed |= MigrateFlowFieldComponent(*object);
        changed |= MigrateWindZoneComponent(document, *object,
                                            (*object)["name"].value_or(std::string{}));
        changed |= MigrateLightComponent(*object);
        changed |= MigrateTransform(*object);
        changed |= MigrateIKSolverComponent(*object, idsByName);
    }

    if (kind == SceneDocumentKind::Scene && !hadEnvironment) {
        changed |= MigrateAmbientFlowFields(document, *objects);
    }
    return changed;
}

} // namespace fbzz::scene
