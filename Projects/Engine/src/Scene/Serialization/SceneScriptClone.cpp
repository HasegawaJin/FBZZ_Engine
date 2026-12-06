/// @file    SceneScriptClone.cpp
/// @brief   Script コンポーネントの複製と、受動複製した Script の遅延生成・初期化を行う。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note SceneSerializer.hpp で公開している関数の実装を、SceneSerializer.cpp から移した。シグネチャと動作は変えていない。
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include "SceneCodecSupport.hpp"
#include <Engine/Core/Diagnostics/Logger.hpp>
#include <Engine/Core/Memory/Allocators/MakeUnique.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace fbzz::scene {

using scene_codec::GuidIndex;
using scene_codec::SceneReadReflector;
using scene_codec::SceneWriteReflector;
using scene_codec::TomlTableFromString;
using scene_codec::TomlTableToString;

/// @note ScriptComponent の複製
ScriptComponent CloneScriptComponent(const ScriptComponent& src,
                                     const Scene* srcScene,
                                     Scene* dstScene,
                                     GameObject* dstOwner)
{
    // GuidIndex の構築は GameObject 数に比例するため、Script ごとに作ると階層複製で
    // GameObject 数 × Script 数になる。重複 id の報告は切る。複製先はロード済みの
    // シーンで、重複があるならそのとき出ている。
    std::optional<GuidIndex> guids;
    if (dstScene) {
        guids.emplace(*dstScene, false);
    }

    ScriptComponent dst{};
    std::unordered_set<std::string> savedIds;
    for (const auto& entry : src.scripts) {
        if (!ScriptFactory::IsValidSavedScriptId(entry.savedScriptId) || !savedIds.insert(entry.savedScriptId).second) {
            FBZZ_LOG_ERROR("CloneScriptComponent: invalid or duplicate saved Script identity");
            return {};
        }
    }
    for (const auto& srcEntry : src.scripts) {
        std::string type;
        bool        enabled = true;
        std::string fieldsToml;

        if (srcEntry.script) {
            Script& script = *srcEntry.script;
            script.ExecuteProfiledCallback(&Script::OnBeforeSerialize, ScriptCallbackKind::BEFORE_SERIALIZE, "OnBeforeSerialize");

            toml::table fields;
            SceneWriteReflector writer(fields, srcScene);
            script.Reflect(writer);

            type       = script.GetTypeName();
            enabled    = script.enabled;
            fieldsToml = TomlTableToString(fields);
        } else if (srcEntry.serialized) {
            // DLL 未登録で実体が無い Script。保持している値をそのまま引き継ぐ。
            type       = srcEntry.serialized->type;
            enabled    = srcEntry.serialized->enabled;
            fieldsToml = srcEntry.serialized->fieldsToml;
        }
        if (type.empty()) {
            continue;
        }

        ScriptEntry& dstEntry = dst.scripts.emplace_back();
        dstEntry.savedScriptId = srcEntry.savedScriptId;
        dstEntry.serialized = core::MakeUnique<SerializedScriptData>();
        dstEntry.serialized->type       = type;
        dstEntry.serialized->enabled    = enabled;
        dstEntry.serialized->fieldsToml = fieldsToml;
        dstEntry.serialized->savedScriptId = dstEntry.savedScriptId;

        dstEntry.script = ScriptFactory::Create(type, dstEntry.savedScriptId);
        if (!dstEntry.script) {
            continue;
        }

        dstEntry.script->SetContext(dstScene, dstOwner);
        dstEntry.script->enabled = enabled;

        const toml::table fields = TomlTableFromString(fieldsToml);
        SceneReadReflector reader(fields, guids ? &*guids : nullptr);
        dstEntry.script->Reflect(reader);
        // 呼出元が全 entry を ComponentArray へ登録した後に callback と typed reference 接続を行う。
    }
    return dst;
}

ScriptComponent CloneScriptComponentPassive(const ScriptComponent& src, const Scene* srcScene)
{
    ScriptComponent dst{};
    std::unordered_set<std::string> savedIds;
    for (const auto& entry : src.scripts) {
        if (!ScriptFactory::IsValidSavedScriptId(entry.savedScriptId) || !savedIds.insert(entry.savedScriptId).second) {
            FBZZ_LOG_ERROR("CloneScriptComponentPassive: invalid or duplicate saved Script identity");
            return {};
        }
    }
    for (const auto& srcEntry : src.scripts) {
        std::string type;
        bool enabled = true;
        std::string fieldsToml;
        if (srcEntry.script) {
            Script& script = *srcEntry.script;
            toml::table fields;
            SceneWriteReflector writer(fields, srcScene);
            script.Reflect(writer);
            type = script.GetTypeName();
            enabled = script.enabled;
            fieldsToml = TomlTableToString(fields);
        } else if (srcEntry.serialized) {
            type = srcEntry.serialized->type;
            enabled = srcEntry.serialized->enabled;
            fieldsToml = srcEntry.serialized->fieldsToml;
        }
        if (type.empty()) {
            continue;
        }

        ScriptEntry& dstEntry = dst.scripts.emplace_back();
        dstEntry.savedScriptId = srcEntry.savedScriptId;
        dstEntry.serialized = core::MakeUnique<SerializedScriptData>();
        dstEntry.serialized->type = type;
        dstEntry.serialized->enabled = enabled;
        dstEntry.serialized->fieldsToml = std::move(fieldsToml);
        dstEntry.serialized->savedScriptId = dstEntry.savedScriptId;
    }
    return dst;
}

void PreparePassiveCopiedScripts(Scene& scene, std::span<const EntityID> owners)
{
    GuidIndex guids(scene, false);
    for (EntityID ownerId : owners) {
        GameObject* owner = scene.GetGameObject(ownerId);
        ScriptComponent* scripts = owner ? owner->GetComponent<ScriptComponent>() : nullptr;
        if (!scripts) {
            continue;
        }
        for (ScriptEntry& entry : scripts->scripts) {
            if (entry.script || !entry.serialized || entry.serialized->type.empty()) {
                continue;
            }
            entry.script = ScriptFactory::Create(entry.serialized->type, entry.savedScriptId);
            if (!entry.script) {
                continue;
            }
            entry.script->SetContext(&scene, owner);
            entry.script->enabled = entry.serialized->enabled;
            const toml::table fields = TomlTableFromString(entry.serialized->fieldsToml);
            SceneReadReflector reader(fields, &guids);
            entry.script->Reflect(reader);
        }
    }
}

void FinalizePassiveCopiedScripts(Scene& scene, std::span<const EntityID> owners)
{
    struct Identity {
        EntityID owner;
        std::string entry;
        std::string birth;
    };
    std::vector<Identity> identities;
    for (EntityID ownerId : owners) {
        GameObject* owner = scene.GetGameObject(ownerId);
        ScriptComponent* scripts = owner ? owner->GetComponent<ScriptComponent>() : nullptr;
        if (!scripts) {
            continue;
        }
        for (ScriptEntry& entry : scripts->scripts) {
            if (!entry.script || entry.m_pendingRemoval) {
                continue;
            }
            identities.push_back({ownerId, entry.inspectionId, entry.script->InspectionId()});
            if (auto* adapter = ManagedScriptRuntime::Instance().FindAdapter(entry.script.get())) {
                adapter->RefreshOwnerBinding();
            }
        }
    }

    const auto findEntry = [&scene](const Identity& identity) -> ScriptEntry* {
        GameObject* owner = scene.GetGameObject(identity.owner);
        ScriptComponent* scripts = owner ? owner->GetComponent<ScriptComponent>() : nullptr;
        if (!scripts) {
            return nullptr;
        }
        const auto found = std::find_if(scripts->scripts.begin(), scripts->scripts.end(),
            [&identity](const ScriptEntry& entry) {
                return entry.inspectionId == identity.entry && !entry.m_pendingRemoval
                    && entry.script && entry.script->InspectionId() == identity.birth;
            });
        return found == scripts->scripts.end() ? nullptr : &*found;
    };

    for (const Identity& identity : identities) {
        ScriptEntry* entry = findEntry(identity);
        if (entry) {
            if (auto* adapter = ManagedScriptRuntime::Instance().FindAdapter(entry->script.get())) {
                adapter->ResolveSavedComponentReferences();
            }
        }
    }
    for (const Identity& identity : identities) {
        ScriptEntry* entry = findEntry(identity);
        if (entry) {
            entry->script->ExecuteProfiledCallback(&Script::OnAfterDeserialize,
                ScriptCallbackKind::AFTER_DESERIALIZE, "OnAfterDeserialize");
        }
    }
}

} // namespace fbzz::scene
