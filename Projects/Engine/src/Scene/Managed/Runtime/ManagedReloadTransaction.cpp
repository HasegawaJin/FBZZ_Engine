/// @file    ManagedReloadTransaction.cpp
/// @brief   マネージドスクリプトの世代交換を、検証・候補の準備・確定・巻き戻しの段階に分けて実行する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ManagedReloadTransaction.hpp"
#include "ManagedFieldRestore.hpp"
#include "ManagedScriptRuntimeState.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <algorithm>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace fbzz::scene {

using managed_detail::InstanceRequest;
using managed_detail::kTypePrefix;

ManagedScriptRuntime::ReloadTransaction::ReloadTransaction(ManagedScriptRuntime& runtime, Scene& scene, bool internalMode)
    : m_runtime(runtime)
    , m_impl(*runtime.m_impl)
    , m_scene(scene)
    , m_internalMode(internalMode)
    , m_inPlay(Script::IsInPlayMode())
{
}

bool ManagedScriptRuntime::ReloadTransaction::Run(const std::filesystem::path& gameAssemblyPath)
{
    m_impl.loader.collectionPending = false;
    if (!RequireIdleBoundary()) {
        return false;
    }
    if (!ValidateSavedScriptIds()) {
        return false;
    }
    if (!LoadCandidateAssembly(gameAssemblyPath)) {
        return false;
    }
    // 確定 (PublishCandidate) までの段階が 1 つでも失敗したら、候補を捨てて旧世代のまま戻る。
    const bool published = PrepareEntries() && RestoreCandidateState() && VerifyTargets() && PublishCandidate();
    if (!published) {
        RollBack();
        return false;
    }
    CommitEntries();
    NotifyReloaded();
    RetireOldGeneration();
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::RequireIdleBoundary()
{
    if (m_impl.calls.scope.callId) {
        m_impl.diagnostic = "Managed replacement requires an idle callback boundary.";
        return false;
    }
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::ValidateSavedScriptIds()
{
    for (const EntityID entity : m_scene.GetEntities<ScriptComponent>()) {
        const auto* component = m_scene.GetComponent<ScriptComponent>(entity);
        std::unordered_set<std::string> savedIds;
        for (const auto& entry : component->scripts) {
            const auto* adapter = m_runtime.FindAdapter(entry.script.get());
            if (!ScriptFactory::IsValidSavedScriptId(entry.savedScriptId) || !savedIds.insert(entry.savedScriptId).second
                || (adapter && adapter->SavedScriptId() != entry.savedScriptId)) {
                m_impl.diagnostic = "Managed reload rejected an invalid, duplicate or mismatched saved Script identity.";
                return false;
            }
        }
    }
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::LoadCandidateAssembly(const std::filesystem::path& gameAssemblyPath)
{
    return m_runtime.LoadCandidate(gameAssemblyPath, m_generation, m_types, m_internalMode);
}

bool ManagedScriptRuntime::ReloadTransaction::PrepareEntries()
{
    for (EntityID entity : m_scene.GetEntities<ScriptComponent>()) {
        auto* component = m_scene.GetComponent<ScriptComponent>(entity);
        auto* object = m_scene.GetGameObject(entity);
        if (!component || !object) {
            continue;
        }
        // 利用者のコールバックでスクリプト配列が拡張される場合があるため、範囲 for のまま配列を辿り、欄の参照は 1 回の準備の間だけ使う。
        for (auto& entry : component->scripts) {
            if (entry.m_pendingRemoval) {
                continue;
            }
            if (!PrepareEntry(entity, *object, entry)) {
                return false;
            }
        }
    }
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::PrepareEntry(EntityID entity, GameObject& object, ScriptEntry& entry)
{
    auto* existing = m_runtime.FindAdapter(entry.script.get());
    std::string key;
    if (existing) {
        key = existing->m_typeName;
    }
    else if (entry.serialized) {
        key = entry.serialized->type;
    }
    if (!key.starts_with(kTypePrefix) && !key.starts_with("cs:")) {
        return true;
    }
    PreparedEntry item;
    item.entity = entity;
    item.inspectionId = entry.inspectionId;
    item.savedScriptId = entry.savedScriptId;
    item.existing = existing;
    const std::string type = ResolveCandidateType(key);
    std::vector<ManagedFieldValue> fields;
    if (existing && !CaptureExisting(item, entry, type, fields)) {
        return false;
    }
    if (std::find(m_types.begin(), m_types.end(), type) == m_types.end()) {
        // 新世代に型が無い欄は、保存データだけを確定時に欄へ戻す。
        if (existing) {
            item.missing = std::move(item.saved);
            item.missing->type = key;
        }
        m_prepared.push_back(std::move(item));
        return true;
    }
    if (!CreateCandidate(item, entry, object, type)) {
        return false;
    }
    return RestoreCandidateFields(m_prepared.back(), entry, fields);
}

std::string ManagedScriptRuntime::ReloadTransaction::ResolveCandidateType(const std::string& key) const
{
    if (!key.starts_with(kTypePrefix) || std::find(m_types.begin(), m_types.end(), key) != m_types.end()) {
        return key;
    }
    const std::string oldName = key.substr(kTypePrefix.size());
    for (const auto& [candidateKey, sourceName] : m_impl.loader.candidate.sourceNames) {
        if (sourceName == oldName) {
            return candidateKey;
        }
    }
    return key;
}

bool ManagedScriptRuntime::ReloadTransaction::CaptureExisting(PreparedEntry& item, const ScriptEntry& entry, const std::string& type,
                                                              std::vector<ManagedFieldValue>& fields)
{
    ManagedScriptAdapter& existing = *item.existing;
    if (!existing.CaptureFields(fields)) {
        return false;
    }
    auto capture = InstanceRequest(ManagedBridgeOp::CAPTURE_RELOAD, existing.Generation(), existing.InstanceId(), existing.OwnerId());
    capture.flags = m_inPlay ? 0 : 1;
    ManagedBridgeReply captured;
    if (!m_runtime.Dispatch(capture, captured, &item.reloadState)) {
        return false;
    }
    toml::table table;
    util::TomlWriteReflector writer(table);
    existing.Reflect(writer);
    managed_detail::PreserveUnknownFields(existing, entry.serialized ? entry.serialized->fieldsToml : std::string{}, table);
    std::ostringstream text;
    text << table;
    item.saved = std::make_unique<SerializedScriptData>(SerializedScriptData{type, text.str(), existing.enabled, entry.savedScriptId});
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::CreateCandidate(PreparedEntry& item, ScriptEntry& entry, GameObject& object,
                                                              const std::string& type)
{
    ManagedScriptAdapter* existing = item.existing;
    const uint64_t owner = existing ? existing->m_ownerId : m_impl.instances.nextOwner++;
    auto request = InstanceRequest(ManagedBridgeOp::CREATE, m_generation, 0, owner);
    const std::string creation = type + '\n' + entry.savedScriptId;
    request.input = creation.data();
    request.inputBytes = static_cast<uint32_t>(creation.size());
    ManagedBridgeReply reply;
    if (!m_runtime.Dispatch(request, reply)) {
        return false;
    }
    item.candidate = std::make_unique<ManagedScriptAdapter>(m_runtime,
        ManagedScriptIdentity{type, m_generation, reply.instanceId, owner, m_impl.loader.candidate.executeAlways[type], entry.savedScriptId});
    item.candidate->m_executionOrder = m_impl.loader.candidate.executionOrders.at(type);
    if (existing) {
        item.candidate->m_referenceBirth = existing->m_referenceBirth;
    }
    item.candidate->m_requiredComponents = m_impl.loader.candidate.requiredComponents.at(type);
    item.candidate->SetContext(&m_scene, &object);
    m_prepared.push_back(std::move(item));
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::RestoreCandidateFields(const PreparedEntry& item, const ScriptEntry& entry,
                                                                     std::vector<ManagedFieldValue>& fields)
{
    ManagedScriptAdapter& candidate = *item.candidate;
    if (!candidate.InitializeFields()) {
        return false;
    }
    if (entry.serialized) {
        // 旧個体が無い欄は、保存済みの設定値を候補のスキーマに照らして読み出す。
        // 旧個体がある欄でも、新世代で増えた設定欄は旧個体から値を取り出せない。その欄だけ保存値から読み、既定値へ戻るのを防ぐ。
        // (旧世代の DLL でシーンを開いてから新世代へ reload すると、保存値は PreserveUnknownFields で entry.serialized に残っている。)
        const bool read = item.existing
            ? managed_detail::ReadSavedFieldsUnknownTo(*item.existing, *entry.serialized, candidate.m_fields, fields)
            : managed_detail::ReadSavedFields(*entry.serialized, candidate.m_fields, fields);
        if (!read) {
            m_impl.diagnostic = "Managed saved primitive fields do not match the candidate schema.";
            return false;
        }
    }
    if (!managed_detail::RestoreFields(m_runtime, candidate, candidate.m_fields, fields)) {
        if (m_impl.diagnostic.empty()) {
            m_impl.diagnostic = "Managed candidate field restore failed.";
        }
        return false;
    }
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::RestoreCandidateState()
{
    // Component cache が新世代の全個体を指せるよう、構築完了後に状態を復元する。失敗しても旧個体は未変更。
    for (auto& item : m_prepared) {
        if (!item.candidate) {
            continue;
        }
        if (!item.reloadState.empty()) {
            auto restore = InstanceRequest(ManagedBridgeOp::RESTORE_RELOAD, m_generation, item.candidate->InstanceId(), item.candidate->OwnerId());
            restore.input = item.reloadState.data();
            restore.inputBytes = static_cast<uint32_t>(item.reloadState.size());
            ManagedBridgeReply reply;
            if (!m_runtime.DispatchPrepared(*item.candidate, restore, reply)) {
                return false;
            }
        }
        if (!item.candidate->ResolveSavedComponentReferences()) {
            return false;
        }
        // 停止済み entry の fault を snapshot が保持する。復元は許すが user callback は再実行しない。
        if (!m_inPlay && (!item.existing || !item.existing->IsRuntimeFaulted())
            && !m_runtime.Invoke(*item.candidate, ManagedCallback::AFTER_DESERIALIZE)) {
            return false;
        }
        if (!item.candidate->ValidateReferences()) {
            return false;
        }
    }
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::VerifyTargets()
{
    for (const auto& item : m_prepared) {
        if (ResolveEntry(item)) {
            continue;
        }
        m_impl.diagnostic = "Managed reload target changed before publication.";
        return false;
    }
    return true;
}

bool ManagedScriptRuntime::ReloadTransaction::PublishCandidate()
{
    m_oldGeneration = m_impl.loader.generation;
    return m_runtime.Publish(m_generation, m_types);
}

void ManagedScriptRuntime::ReloadTransaction::CommitEntries()
{
    for (auto& item : m_prepared) {
        auto* entry = ResolveEntry(item);
        if (!entry) {
            continue;
        }
        if (item.candidate && item.existing) {
            if (!ReplaceExistingInstance(item, entry)) {
                continue;
            }
        } else if (item.candidate) {
            item.candidate->enabled = entry->serialized ? entry->serialized->enabled : true;
            m_impl.instances.AddAdapter(item.candidate->m_ownerId, item.candidate.get());
            entry->script = std::move(item.candidate);
        } else if (item.missing) {
            entry->serialized = std::move(item.missing);
            entry->script.reset();
        }
        if (!m_inPlay || !item.existing) {
            entry->m_awoken = false;
            entry->m_started = false;
        }
    }
}

bool ManagedScriptRuntime::ReloadTransaction::ReplaceExistingInstance(PreparedEntry& item, ScriptEntry*& entry)
{
    ManagedScriptAdapter& existing = *item.existing;
    if (m_inPlay && !existing.m_runtimeFaulted) {
        existing.Invoke(ManagedCallback::RELOAD_RETIRED);
    }
    // 旧個体の callback が欄を消す場合があるため、通知の後で欄を引き直す。
    entry = ResolveEntry(item);
    if (!entry) {
        return false;
    }
    if (m_inPlay) {
        m_runtime.CancelOwned(existing);
        m_runtime.ReleaseOwnedObjects(existing);
    }
    auto request = InstanceRequest(ManagedBridgeOp::RELEASE_INSTANCE, existing.m_generation, existing.m_instanceId, existing.m_ownerId);
    ManagedBridgeReply reply;
    m_runtime.Dispatch(request, reply);
    existing.CommitInstance(m_generation, item.candidate->m_instanceId, std::move(item.candidate->m_fields), m_inPlay);
    existing.m_executeAlways = item.candidate->m_executeAlways;
    existing.m_executionOrder = item.candidate->m_executionOrder;
    existing.m_requiredComponents = std::move(item.candidate->m_requiredComponents);
    existing.m_typeName = item.candidate->m_typeName;
    entry->serialized = std::move(item.saved);
    item.candidate->m_instanceId = 0;
    item.candidate->m_ownerId = 0;
    return true;
}

void ManagedScriptRuntime::ReloadTransaction::NotifyReloaded()
{
    for (auto& item : m_prepared) {
        auto* entry = ResolveEntry(item);
        if (!m_inPlay || !item.existing || !entry || item.existing->m_runtimeFaulted) {
            continue;
        }
        item.existing->Invoke(ManagedCallback::AFTER_RELOAD);
        entry = ResolveEntry(item);
        if (entry && entry->m_started && item.existing->enabled && !item.existing->m_runtimeFaulted) {
            item.existing->Invoke(ManagedCallback::CONNECT);
        }
    }
}

void ManagedScriptRuntime::ReloadTransaction::RetireOldGeneration()
{
    if (m_impl.instances.HasAdapterOfGeneration(m_oldGeneration)) {
        m_impl.loader.deferredRetirements.insert(m_oldGeneration);
    }
    else {
        m_runtime.Retire(m_oldGeneration);
    }
}

void ManagedScriptRuntime::ReloadTransaction::RollBack()
{
    const std::string diagnostic = m_impl.diagnostic;
    for (auto& item : m_prepared) {
        if (!item.candidate) {
            continue;
        }
        auto request = InstanceRequest(ManagedBridgeOp::RELEASE_INSTANCE, m_generation, item.candidate->m_instanceId, item.candidate->m_ownerId);
        ManagedBridgeReply reply;
        m_runtime.Dispatch(request, reply);
        item.candidate->m_instanceId = 0;
        item.candidate->m_ownerId = 0;
    }
    m_prepared.clear();
    m_runtime.Retire(m_generation);
    m_impl.diagnostic = diagnostic;
}

ScriptEntry* ManagedScriptRuntime::ReloadTransaction::ResolveEntry(const PreparedEntry& item) const
{
    auto* component = m_scene.GetComponent<ScriptComponent>(item.entity);
    if (!component) {
        return nullptr;
    }
    for (auto& entry : component->scripts) {
        if (entry.inspectionId == item.inspectionId && entry.savedScriptId == item.savedScriptId
            && (!item.existing || entry.script.get() == item.existing)) {
            return &entry;
        }
    }
    return nullptr;
}

}
