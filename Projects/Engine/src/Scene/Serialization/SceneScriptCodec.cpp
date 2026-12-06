/// @file    SceneScriptCodec.cpp
/// @brief   シーンの保存形式から Script コンポーネントを復元し、保存形式の検証と初期化を行うコーデック。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneScriptCodec.hpp"
#include "SceneCodecSupport.hpp"
#include <Engine/Core/Diagnostics/Logger.hpp>
#include <Engine/Core/Memory/Allocators/MakeUnique.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

namespace fbzz::scene::scene_codec {

bool ValidateSavedScriptIds(const toml::array& objects)
{
    for (const auto& item : objects) {
        const auto* owner = item.as_table();
        const auto* scripts = owner ? (*owner)["ScriptComponents"].as_array() : nullptr;
        if (!scripts) {
            continue;
        }
        std::unordered_set<std::string> ids;
        for (const auto& node : *scripts) {
            const auto* script = node.as_table();
            if (!script || (*script)["type"].value_or(std::string{}).empty()) {
                continue;
            }
            if (!script->contains("savedScriptId")) {
                continue;
            }
            const auto id = (*script)["savedScriptId"].value<std::string>();
            if (!id || !ScriptFactory::IsValidSavedScriptId(*id) || !ids.insert(*id).second) {
                FBZZ_LOG_ERROR("SceneSerializer: invalid or duplicate saved Script identity in owner '%s'",
                    (*owner)["instanceId"].value_or(std::string{}).c_str());
                return false;
            }
        }
    }
    return true;
}

toml::table MakeScriptEntryTable(const SerializedScriptData& saved, toml::table fieldsTbl)
{
    toml::table scTbl;
    scTbl.insert("type", saved.type);
    scTbl.insert("enabled", saved.enabled);
    scTbl.insert("savedScriptId", saved.savedScriptId);
    scTbl.insert("fields", std::move(fieldsTbl));
    return scTbl;
}

void ReadSavedScriptComponents(Scene& scene, GameObject& owner, const toml::table& object,
                               std::vector<Script*>& pending, const ScriptRestoreOptions& options)
{
    const auto* savedScripts = object["ScriptComponents"].as_array();
    if (!savedScripts) {
        return;
    }

    ScriptComponent component{};
    for (const auto& item : *savedScripts) {
        const auto* saved = item.as_table();
        if (!saved) {
            continue;
        }
        const std::string type = (*saved)["type"].value_or(std::string{});
        if (type.empty()) {
            continue;
        }

        const bool enabled = (*saved)["enabled"].value_or(true);
        const auto* fields = (*saved)["fields"].as_table();
        const std::string fieldsToml = fields ? TomlTableToString(*fields) : std::string{};

        ScriptEntry& entry = component.scripts.emplace_back();
        entry.savedScriptId = (*saved)["savedScriptId"].value_or(entry.savedScriptId);
        entry.serialized = core::MakeUnique<SerializedScriptData>();
        entry.serialized->type = type;
        entry.serialized->enabled = enabled;
        entry.serialized->fieldsToml = fieldsToml;
        entry.serialized->savedScriptId = entry.savedScriptId;
        if (options.passive) {
            continue;
        }

        auto script = ScriptFactory::Create(type, entry.savedScriptId);
        if (!script) {
            FBZZ_LOG_DEBUG("%s: script type pending registration '%s'", options.logSource, type.c_str());
            auto* unresolved = options.unresolvedTypes;
            if (unresolved && std::find(unresolved->begin(), unresolved->end(), type) == unresolved->end()) {
                unresolved->push_back(type);
            }
            continue;
        }

        script->SetContext(&scene, &owner);
        script->enabled = enabled;
        auto& runtime = ManagedScriptRuntime::Instance();
        if (auto* adapter = runtime.FindAdapter(script.get())) {
            if (!runtime.RestoreSettingsToml(*adapter, fieldsToml)) {
                FBZZ_LOG_ERROR("%s: invalid managed settings retained as Missing Script '%s'",
                               options.logSource, type.c_str());
                continue;
            }
        } else if (fields) {
            SceneReadReflector reflector(*fields);
            script->Reflect(reflector);
        }

        // 参照とコールバックは、後続の GameObject と Script も作成してから処理する。
        pending.push_back(script.get());
        entry.script = std::move(script);
    }

    if (!component.scripts.empty()) {
        owner.AddComponent<ScriptComponent>(std::move(component));
    }
}

void RebindScriptContexts(Scene& scene)
{
    for (auto& gameObject : scene.GameObjects()) {
        auto* scripts = gameObject.GetComponent<ScriptComponent>();
        if (!scripts) {
            continue;
        }
        for (auto& entry : scripts->scripts)
            if (entry.script) {
                entry.script->SetContext(&scene, &gameObject);
            }
    }
}

void FinalizeDeserializedScripts(const std::vector<Script*>& scripts, void (*pump)())
{
    if (scripts.empty()) {
        return;
    }
    auto& runtime = ManagedScriptRuntime::Instance();
    for (Script* script : scripts)
        if (auto* adapter = runtime.FindAdapter(script)) {
            adapter->RefreshOwnerBinding();
        }
    for (Script* script : scripts)
        if (auto* adapter = runtime.FindAdapter(script)) {
            adapter->ResolveSavedComponentReferences();
        }

    for (Script* script : scripts) {
        if (pump) {
            pump();
        }
        if (auto* adapter = runtime.FindAdapter(script); adapter && !adapter->ValidateReferences()) {
            adapter->BlockForMissingRequirements();
        }
        script->ExecuteProfiledCallback(&Script::OnAfterDeserialize, ScriptCallbackKind::AFTER_DESERIALIZE, "OnAfterDeserialize");
        script->ExecuteProfiledCallback(&Script::OnValidate, ScriptCallbackKind::VALIDATE, "OnValidate");
    }
}

ScriptSaveSnapshots::ScriptSaveSnapshots(Scene& scene, const std::vector<EntityID>& objects, bool subtree)
    : m_scene(scene)
    , m_objects(objects)
    , m_subtree(subtree)
{
}

bool ScriptSaveSnapshots::Collect(std::string& diagnostic)
{
    Scene& scene = m_scene;
    const auto& objects = m_objects;
    auto& scriptSnapshots = m_snapshots;
    auto& scriptOrder = m_order;
    auto& objectIdentities = m_identities;
    objectIdentities.reserve(objects.size());
    for (EntityID id : objects) {
        auto& go = *scene.GetGameObject(id);
        objectIdentities.emplace(go.instanceId, go.GetID());
        auto* scripts = go.GetComponent<ScriptComponent>();
        if (!scripts) {
            continue;
        }
        std::unordered_set<std::string> savedIds;
        for (auto& entry : scripts->scripts) {
            const auto* adapter = ManagedScriptRuntime::Instance().FindAdapter(entry.script.get());
            if (!ScriptFactory::IsValidSavedScriptId(entry.savedScriptId) || !savedIds.insert(entry.savedScriptId).second
                || (adapter && adapter->SavedScriptId() != entry.savedScriptId)) {
                diagnostic = "Invalid, duplicate or mismatched saved Script identity for owner " + go.instanceId;
                FBZZ_LOG_ERROR("SceneSerializer: %s", diagnostic.c_str());
                return false;
            }
            ScriptSnapshot snapshot;
            snapshot.owner = go.GetID();
            snapshot.ownerGuid = go.instanceId;
            snapshot.entryId = entry.inspectionId;
            snapshot.savedScriptId = entry.savedScriptId;
            snapshot.expected = entry.script.get();
            scriptOrder.push_back(entry.inspectionId);
            if (!scriptSnapshots.emplace(entry.inspectionId, std::move(snapshot)).second) {
                diagnostic = "Script inspection identities are not unique.";
                FBZZ_LOG_ERROR("SceneSerializer: Script serialization failed: %s", diagnostic.c_str());
                return false;
            }
        }
    }
    return true;
}

ScriptEntry* ScriptSaveSnapshots::ResolveEntry(const ScriptSnapshot& snapshot) const
{
    Scene& scene = m_scene;
    GameObject* owner = scene.GetGameObject(snapshot.owner);
    if (!owner || owner->IsRuntimeGenerated() || owner->instanceId != snapshot.ownerGuid) {
        return nullptr;
    }
    auto* scripts = owner->GetComponent<ScriptComponent>();
    if (!scripts) {
        return nullptr;
    }
    for (auto& entry : scripts->scripts)
        if (entry.inspectionId == snapshot.entryId && entry.savedScriptId == snapshot.savedScriptId
            && entry.script.get() == snapshot.expected) {
            return &entry;
        }
    return nullptr;
}

bool ScriptSaveSnapshots::CollectionUnchanged() const
{
    Scene& scene = m_scene;
    const auto& objects = m_objects;
    const bool subtree = m_subtree;
    const auto& scriptSnapshots = m_snapshots;
    const auto& objectIdentities = m_identities;
    size_t objectCount = 0;
    size_t scriptCount = 0;
    const auto verifyObject = [&](GameObject& go) {
        ++objectCount;
        const auto object = objectIdentities.find(go.instanceId);
        if (object == objectIdentities.end() || object->second != go.GetID()) {
            return false;
        }
        auto* scripts = go.GetComponent<ScriptComponent>();
        if (!scripts) {
            return true;
        }
        for (auto& entry : scripts->scripts) {
            ++scriptCount;
            const auto snapshot = scriptSnapshots.find(entry.inspectionId);
            if (snapshot == scriptSnapshots.end() || snapshot->second.owner != go.GetID()
                || snapshot->second.savedScriptId != entry.savedScriptId
                || snapshot->second.expected != entry.script.get()) {
                return false;
            }
        }
        return true;
    };
    if (subtree) {
        for (EntityID id : objects) {
            auto* go = scene.GetGameObject(id);
            if (!go || go->IsRuntimeGenerated() || !verifyObject(*go)) {
                return false;
            }
        }
    } else {
        for (auto& go : scene.GameObjects())
            if (!go.IsRuntimeGenerated() && !verifyObject(go)) {
                return false;
            }
    }
    return objectCount == objectIdentities.size() && scriptCount == scriptSnapshots.size();
}

bool ScriptSaveSnapshots::ReportChangedCollection(std::string& diagnostic)
{
    diagnostic = "GameObject or Script collection changed during serialization.";
    FBZZ_LOG_ERROR("SceneSerializer: Script serialization failed: %s", diagnostic.c_str());
    return false;
}

bool ScriptSaveSnapshots::Capture(bool passiveClone, std::string& diagnostic)
{
    Scene& scene = m_scene;
    auto& scriptSnapshots = m_snapshots;
    const auto& scriptOrder = m_order;
    for (const auto& entryId : scriptOrder) {
        auto& snapshot = scriptSnapshots.find(entryId)->second;
        ScriptEntry* entry = ResolveEntry(snapshot);
        if (!entry) {
            return ReportChangedCollection(diagnostic);
        }
        if (!entry->script) {
            if (entry->serialized) {
                snapshot.saved = *entry->serialized;
                snapshot.saved.savedScriptId = entry->savedScriptId;
                snapshot.fields = TomlTableFromString(entry->serialized->fieldsToml);
            }
            continue;
        }
        GameObject* owner = scene.GetGameObject(snapshot.owner);
        const std::string ownerName = owner->name;
        entry->script->SetContext(&scene, owner);
        SceneWriteReflector reflector(snapshot.fields, &scene);
        auto* adapter = ManagedScriptRuntime::Instance().FindAdapter(entry->script.get());
        if (adapter) {
            if (!adapter->ReflectForSerialization(reflector, diagnostic, !passiveClone)) {
                diagnostic = ownerName + ": " + diagnostic;
                FBZZ_LOG_ERROR("SceneSerializer: Script serialization failed: %s", diagnostic.c_str());
                return false;
            }
        } else {
            if (!passiveClone) {
                entry->script->ExecuteProfiledCallback(&Script::OnBeforeSerialize, ScriptCallbackKind::BEFORE_SERIALIZE, "OnBeforeSerialize");
            }
            entry = ResolveEntry(snapshot);
            if (!entry) {
                return ReportChangedCollection(diagnostic);
            }
            entry->script->Reflect(reflector);
        }
        // user callback を越えて ScriptEntry や GameObject の pointer を保持しない。
        entry = ResolveEntry(snapshot);
        if (!entry) {
            return ReportChangedCollection(diagnostic);
        }
        if (adapter && entry->serialized) {
            const toml::parse_result parsed = toml::parse(entry->serialized->fieldsToml);
            if (!parsed) {
                diagnostic = ownerName + ": " + entry->script->GetTypeName() + ": Previous saved fields are malformed.";
                FBZZ_LOG_ERROR("SceneSerializer: Script serialization failed: %s", diagnostic.c_str());
                return false;
            }
            const toml::table& preserved = parsed.table();
            for (const auto& [key, value] : preserved) {
                const std::string_view savedKey = key.str();
                const bool recognized = std::any_of(adapter->Fields().begin(), adapter->Fields().end(), [&](const ManagedFieldDescriptor& field) {
                    return field.name == savedKey || std::find(field.previousKeys.begin(), field.previousKeys.end(), savedKey) != field.previousKeys.end();
                });
                if (!recognized) {
                    snapshot.fields.insert(key, value);
                }
            }
        }
        snapshot.saved = {entry->script->GetTypeName(), passiveClone ? std::string{} : TomlTableToString(snapshot.fields),
                          entry->script->enabled, entry->savedScriptId};
    }
    if (!scriptOrder.empty() && !CollectionUnchanged()) {
        return ReportChangedCollection(diagnostic);
    }
    return true;
}

bool ScriptSaveSnapshots::WriteScriptComponents(GameObject& go, toml::table& goTbl, std::string& diagnostic)
{
    auto& scriptSnapshots = m_snapshots;
    if (auto* sc = go.GetComponent<ScriptComponent>()) {
        toml::array scriptsArr;
        for (auto& entry : sc->scripts) {
            const auto found = scriptSnapshots.find(entry.inspectionId);
            if (found == scriptSnapshots.end() || found->second.expected != entry.script.get()) {
                return ReportChangedCollection(diagnostic);
            }
            auto& snapshot = found->second;
            if (!snapshot.saved.type.empty()) {
                scriptsArr.push_back(scene_codec::MakeScriptEntryTable(snapshot.saved, std::move(snapshot.fields)));
            }
        }

        if (!scriptsArr.empty()) {
            goTbl.insert("ScriptComponents", std::move(scriptsArr));
        }
    }
    return true;
}

bool ScriptSaveSnapshots::Commit(bool passiveClone, std::string& diagnostic)
{
    auto& scriptSnapshots = m_snapshots;
    if (!CollectionUnchanged()) {
        return ReportChangedCollection(diagnostic);
    }
    for (auto& [entryId, snapshot] : scriptSnapshots) {
        if (passiveClone) {
            break;
        }
        if (!snapshot.expected) {
            continue;
        }
        ScriptEntry* entry = ResolveEntry(snapshot);
        if (!entry->serialized) {
            entry->serialized = core::MakeUnique<SerializedScriptData>();
        }
        *entry->serialized = std::move(snapshot.saved);
    }
    return true;
}

} // namespace fbzz::scene::scene_codec
