/// @file    ManagedScriptRuntime.cpp
/// @brief   .NET Host の起動、世代の切り替えとスクリプト個体の所有。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include "ManagedScriptRuntimeState.hpp"
#include "ManagedFieldRestore.hpp"
#include "ManagedReloadTransaction.hpp"
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Engine/Scene/Scripting/ScriptValidation.hpp>
#include <Engine/Scene/Scripting/ScriptEvent.hpp>
#include "../Objects/ManagedObjectControls.hpp"
#include <Engine/Serialization/TomlReflector.hpp>
#include <Core/Logger/Logger.hpp>
#include "../Interop/ManagedFieldCodec.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <coreclr_delegates.h>
#include <hostfxr.h>
#include <nethost.h>

namespace fbzz::scene {
namespace {

using managed_detail::GIZMO_CALLBACK_MASK;
using managed_detail::InstanceRequest;
using managed_detail::LIFECYCLE_CALLBACK_MASK;
using managed_detail::TYPE_GIZMO_METADATA_FLAG;
using managed_detail::TYPE_LIFECYCLE_METADATA_FLAG;
using managed_detail::kTypePrefix;

bool IsReadOperation(ManagedBridgeOp op)
{
    return op == ManagedBridgeOp::GET_TYPE || op == ManagedBridgeOp::GET_FIELD
        || op == ManagedBridgeOp::READ_FIELD || op == ManagedBridgeOp::GET_DIAGNOSTICS
        || op == ManagedBridgeOp::DISCOVER_SOURCE || op == ManagedBridgeOp::GET_API_CATALOG || op == ManagedBridgeOp::CAPTURE_RELOAD
        || op == ManagedBridgeOp::GET_SETTINGS_SNAPSHOT || op == ManagedBridgeOp::GET_SETTINGS_REVISION
        || op == ManagedBridgeOp::GET_PREPARED_SETTINGS || op == ManagedBridgeOp::GET_PREPARED_REVIEW
        || op == ManagedBridgeOp::READ_OBSERVATION || op == ManagedBridgeOp::READ_SETTINGS_PAGE
        || op == ManagedBridgeOp::GET_DATA_ASSET_SCHEMA || op == ManagedBridgeOp::READ_DATA_ASSET_PAGE || op == ManagedBridgeOp::READ_PREPARED_DATA_ASSET;
}

/// @brief hostfxr を読み込み、アセンブリを読み込む関数 (delegate) を得る。
/// @param[in,out] loader hostfxr のモジュールを保持する読み込み状態。
/// @param[in] runtimeConfig ホストの runtimeconfig のパス。
/// @param[in,out] diagnostic 失敗の診断の書き込み先。
/// @param[out] delegate 得た関数 (load_assembly_and_get_function_pointer)。
/// @return 得られたら true。
bool AcquireAssemblyDelegate(ManagedAssemblyLoader& loader, const std::filesystem::path& runtimeConfig, std::string& diagnostic, void*& delegate)
{
    size_t pathLength = 0;
    get_hostfxr_path(nullptr, &pathLength, nullptr);
    if (!pathLength) {
        diagnostic = "Installed .NET hostfxr could not be located.";
        return false;
    }
    std::vector<char_t> hostPath(pathLength);
    if (get_hostfxr_path(hostPath.data(), &pathLength, nullptr) != 0) {
        diagnostic = "Installed .NET hostfxr path lookup failed.";
        return false;
    }
    if (!loader.hostModule) {
        loader.hostModule = LoadLibraryW(hostPath.data());
    }
    if (!loader.hostModule) {
        diagnostic = "LoadLibrary failed for .NET hostfxr.";
        return false;
    }
    /// @see https://learn.microsoft.com/en-us/dotnet/core/tutorials/netcore-hosting hostfxr lifetime と runtime delegate。
    const auto initialize = std::bit_cast<hostfxr_initialize_for_runtime_config_fn>(GetProcAddress(loader.hostModule, "hostfxr_initialize_for_runtime_config"));
    const auto getDelegate = std::bit_cast<hostfxr_get_runtime_delegate_fn>(GetProcAddress(loader.hostModule, "hostfxr_get_runtime_delegate"));
    const auto close = std::bit_cast<hostfxr_close_fn>(GetProcAddress(loader.hostModule, "hostfxr_close"));
    if (!initialize || !getDelegate || !close) {
        diagnostic = "Installed hostfxr does not export the required hosting functions.";
        return false;
    }
    hostfxr_handle context = nullptr;
    const int initialized = initialize(runtimeConfig.c_str(), nullptr, &context);
    if (initialized < 0 || !context) {
        diagnostic = "hostfxr rejected the managed runtime configuration (" + std::to_string(initialized) + ").";
        if (context) {
            close(context);
        }
        return false;
    }
    const int delegated = getDelegate(context, hdt_load_assembly_and_get_function_pointer, &delegate);
    close(context);
    if (delegated < 0 || !delegate) {
        diagnostic = "hostfxr could not acquire the assembly loading delegate.";
        return false;
    }
    return true;
}

/// @brief 呼び出しスコープと一致する callback 要求か。
/// @param[in] request Host へ渡す INVOKE 要求。
/// @param[in] scope 実行中の native → managed 呼び出しのスコープ。
bool MatchesActiveScope(const ManagedBridgeRequest& request, const ManagedCallScope::Scope& scope)
{
    return scope.callId && request.callId && request.callId == scope.callId && request.generation == scope.generation
        && request.instanceId == scope.instanceId && request.ownerId == scope.ownerId
        && request.index == static_cast<uint32_t>(scope.callback);
}

/// @brief 直接の ABI 操作が成功記録を無効にする場合に、所有者接続の記録を失効させる。
/// @param[in,out] instances 所有者接続の記録を持つ個体表。
/// @param[in] request Host へ渡す要求。
void InvalidateOwnerBindings(ManagedInstanceTable& instances, const ManagedBridgeRequest& request)
{
    if (request.op == ManagedBridgeOp::BIND_OWNER || request.op == ManagedBridgeOp::RELEASE_INSTANCE) {
        instances.ownerBindings.erase(request.instanceId);
    } else if (request.op == ManagedBridgeOp::RETIRE_GENERATION) {
        std::erase_if(instances.ownerBindings, [&request](const auto& item) { return item.second.generation == request.generation; });
    } else if (request.op == ManagedBridgeOp::SHUTDOWN || request.op == ManagedBridgeOp::INITIALIZE) {
        instances.ownerBindings.clear();
    }
}

}

ManagedScriptRuntime* ManagedScriptRuntime::m_liveRuntime = nullptr;

ManagedScriptRuntime::ManagedScriptRuntime()
{
    // facade の Script destructor が購読を解除するため、event bus を Runtime より先に初期化して終了時の寿命を保証する。
    /// @see https://eel.is/c++draft/basic.start.term static オブジェクトは初期化完了の逆順で破棄される。
    (void)ScriptEventBus::SubscriptionCount();
    m_impl = std::make_unique<Impl>();
    m_liveRuntime = this;
}

ManagedScriptRuntime& ManagedScriptRuntime::Instance()
{
    static ManagedScriptRuntime runtime;
    return runtime;
}

/// @note CLR が thread state を破棄した後に呼ばれ得るため、static destruction から managed Dispatch/FreeLibrary は実行しない。
ManagedScriptRuntime::~ManagedScriptRuntime()
{
    if (m_liveRuntime == this) {
        m_liveRuntime = nullptr;
    }
}
void ManagedScriptRuntime::RetireScene(Scene& scene)
{
    if (m_liveRuntime) {
        m_liveRuntime->m_impl->instances.objects.RetireScene(scene);
    }
}
void ManagedScriptRuntime::RetireObject(Scene& scene, EntityID entity)
{
    if (m_liveRuntime) {
        m_liveRuntime->m_impl->instances.objects.RetireObject(scene, entity);
    }
}

bool ManagedScriptRuntime::Initialize(const std::filesystem::path& hostDirectory)
{
    m_impl->loader.collectionPending = false;
    // メインスレッド専用。すでにホストの入口があれば初期化済みとして戻る。
    if (std::this_thread::get_id() != m_impl->loader.mainThread) {
        return false;
    }
    if (m_impl->loader.dispatch) {
        return true;
    }
    // ホストの runtimeconfig とアセンブリの存在を確かめる。
    const auto runtimeConfig = hostDirectory / L"Fbzz.ManagedHost.runtimeconfig.json";
    const auto hostAssembly = hostDirectory / L"Fbzz.ManagedHost.dll";
    std::error_code error;
    if (!std::filesystem::is_regular_file(runtimeConfig, error) || !std::filesystem::is_regular_file(hostAssembly, error)) {
        m_impl->diagnostic = "Managed Host DLL/runtimeconfig was not found in " + hostDirectory.generic_string();
        return false;
    }
    // .NET の hostfxr を探して読み込み、ランタイムを初期化して、アセンブリを読む関数 (delegate) を得る。
    void* delegate = nullptr;
    if (!AcquireAssemblyDelegate(m_impl->loader, runtimeConfig, m_impl->diagnostic, delegate)) {
        return false;
    }
    // マネージドホストの Dispatch の入口を読み込む。
    const auto loadAssembly = std::bit_cast<load_assembly_and_get_function_pointer_fn>(delegate);
    void* entry = nullptr;
    const int loaded = loadAssembly(hostAssembly.c_str(), L"Fbzz.ManagedHost.EntryPoint, Fbzz.ManagedHost",
        L"Dispatch", UNMANAGEDCALLERSONLY_METHOD, nullptr, &entry);
    if (loaded < 0 || !entry) {
        m_impl->diagnostic = "The managed Host Dispatch entry could not be loaded (" + std::to_string(loaded) + ").";
        return false;
    }
    m_impl->loader.dispatch = std::bit_cast<ManagedBridgeDispatch>(entry);
    // 最初の呼び出しで、ブリッジのスキーマのハッシュと構造体の大きさ、ネイティブ側の入口を渡して整合を確かめる。合わなければ入口を捨てて失敗にする。
    ManagedBridgeRequest request;
    request.generation = kManagedBridgeSchemaHash;
    request.integer = std::bit_cast<int64_t>(&ManagedScriptRuntime::NativeDispatch);
    request.index = sizeof(ManagedBridgeRequest);
    request.flags = sizeof(ManagedBridgeReply);
    ManagedBridgeReply reply;
    if (!Dispatch(request, reply) || reply.generation != kManagedBridgeSchemaHash) {
        m_impl->loader.dispatch = nullptr;
        if (m_impl->diagnostic.empty()) {
            m_impl->diagnostic = "Managed Host ABI schema did not match.";
        }
        return false;
    }
    m_impl->loader.hostDirectory = hostDirectory;
    m_impl->diagnostic.clear();
    return true;
}

bool ManagedScriptRuntime::Dispatch(ManagedBridgeRequest request, ManagedBridgeReply& reply, std::string* output)
{
    if (!m_impl->loader.dispatch || std::this_thread::get_id() != m_impl->loader.mainThread) {
        reply.status = ManagedBridgeStatus::INVALID_SCOPE;
        return false;
    }
    // 不正な callback 要求は CLR へ入る前に拒否し、ユーザーの部分的変更や Host だけの fault を作らない。
    if (request.op == ManagedBridgeOp::INVOKE && !MatchesActiveScope(request, m_impl->calls.scope)) {
        reply = {};
        reply.status = ManagedBridgeStatus::INVALID_SCOPE;
        m_impl->diagnostic = "Managed callback request does not match the active native invocation scope.";
        if (output) {
            output->clear();
        }
        return false;
    }
    // 直接の ABI 操作も成功記録を失効させる。失敗しても再検証し、ownerId 省略の解放も個体 ID で扱う。
    InvalidateOwnerBindings(m_impl->instances, request);
    // 空の呼び出しを飛ばす最適化の記録を、失効させる関数。
    const auto invalidateEmptyCallbackSkip = [&] {
        const auto found = m_impl->instances.adapters.find(request.ownerId);
        if (found != m_impl->instances.adapters.end() && found->second->Generation() == request.generation
            && found->second->InstanceId() == request.instanceId) {
            m_impl->instances.failedCallbackInstances.insert(request.instanceId);
        }
    };
    // 出力バッファを用意し、足りなければ広げて、同じ要求をやり直す。
    std::array<char, 8192> buffer;
    std::vector<char> expanded;
    char* data = buffer.data();
    uint32_t capacity = static_cast<uint32_t>(buffer.size());
    for (;;) {
        request.output = data;
        request.outputCapacity = capacity;
        reply = {};
        const auto status = static_cast<ManagedBridgeStatus>(m_impl->loader.dispatch(&request, &reply));
        if (status != reply.status) {
            invalidateEmptyCallbackSkip();
            reply.status = ManagedBridgeStatus::ABI_MISMATCH;
            m_impl->diagnostic = "Managed Host returned inconsistent status values.";
            return false;
        }
        // 読み取り操作で出力が足りなければ、必要な大きさへ広げて再実行する。
        if (status == ManagedBridgeStatus::BUFFER_TOO_SMALL && IsReadOperation(request.op)
            && reply.outputBytes > capacity) {
            expanded.resize(reply.outputBytes);
            data = expanded.data();
            capacity = static_cast<uint32_t>(expanded.size());
            continue;
        }
        if (reply.outputBytes > capacity) {
            invalidateEmptyCallbackSkip();
            m_impl->diagnostic = "Managed Host output exceeded the caller buffer.";
            return false;
        }
        if (output) {
            if (reply.outputBytes) {
                output->assign(data, reply.outputBytes);
            }
            else {
                output->clear();
            }
        }
        if (status != ManagedBridgeStatus::OK) {
            invalidateEmptyCallbackSkip();
            m_impl->diagnostic = reply.outputBytes ? std::string(data, reply.outputBytes)
                : "Managed Host status " + std::to_string(static_cast<int>(status));
            if (status != ManagedBridgeStatus::NOT_FOUND && status != ManagedBridgeStatus::COLLECTION_PENDING)
                FBZZ_LOG_ERROR("Managed Script: %s", m_impl->diagnostic.c_str());
            return false;
        }
        if (request.op == ManagedBridgeOp::RELEASE_INSTANCE) {
            m_impl->instances.failedCallbackInstances.erase(request.instanceId);
        }
        return true;
    }
}

bool ManagedScriptRuntime::IsLoaded() const
{
    return m_impl->loader.generation != 0;
}
bool ManagedScriptRuntime::IsCollectionPending() const
{
    return m_impl->loader.collectionPending;
}
const std::string& ManagedScriptRuntime::LastDiagnostic() const
{
    return m_impl->diagnostic;
}
bool ManagedScriptRuntime::IsDispatchIdle() const
{
    return std::this_thread::get_id() == m_impl->loader.mainThread && !m_impl->calls.scope.callId && !m_impl->instances.preparation && m_impl->instances.settingsPreparation.empty();
}
uint64_t ManagedScriptRuntime::GetAppliedGeneration() const
{
    return m_impl->loader.generation;
}
std::string ManagedScriptRuntime::GetTypeSourcesJson(std::string_view typeKey) const
{
    const auto found = m_impl->loader.applied.sources.find(std::string(typeKey));
    return found == m_impl->loader.applied.sources.end() ? "[]" : found->second;
}

ManagedScriptAdapter* ManagedScriptRuntime::FindAdapter(const Script* script) const
{
    return m_impl->instances.FindAdapter(script);
}

std::string ManagedScriptRuntime::GetTypeSchemaJson(std::string_view typeKey) const
{
    const auto schema = m_impl->loader.applied.schemas.find(std::string(typeKey));
    return schema == m_impl->loader.applied.schemas.end() ? std::string{} : schema->second;
}

bool ManagedScriptRuntime::DiscoverSourceCatalog(const std::filesystem::path& assemblyPath, std::string& sourceJson)
{
    std::error_code error;
    const auto absolute = std::filesystem::absolute(assemblyPath, error);
    if (error) {
        return false;
    }
    const auto utf8 = absolute.u8string();
    const std::string input(utf8.begin(), utf8.end());
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::DISCOVER_SOURCE;
    request.input = input.data();
    request.inputBytes = static_cast<uint32_t>(input.size());
    ManagedBridgeReply reply;
    return Dispatch(request, reply, &sourceJson);
}

bool ManagedScriptRuntime::GetApiCatalog(std::string& json)
{
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::GET_API_CATALOG;
    ManagedBridgeReply reply;
    return Dispatch(request, reply, &json);
}

void ManagedScriptRuntime::Impl::RebindContext(ManagedScriptAdapter& adapter)
{
    bridges.servicesBridge.CancelCursorOwner(adapter.OwnerId());
    adapter.m_boundScene = adapter.m_scene;
    adapter.m_boundObject = adapter.m_gameObject;
    adapter.m_contextSceneGeneration = 0;
    adapter.m_contextEntity = EntityID::INVALID;
    adapter.m_objectId = 0;
    if (!adapter.m_scene || !adapter.m_gameObject) {
        return;
    }
    // 非所有 pointer を dereference せず、Scene 所有物との一致を先に確認する。
    for (GameObject& object : adapter.m_scene->GameObjects()) {
        if (&object != adapter.m_gameObject) {
            continue;
        }
        adapter.m_contextSceneGeneration = adapter.m_scene->GetRenderSceneGeneration();
        adapter.m_contextEntity = object.GetID();
        adapter.m_objectId = instances.RegisterObject(*adapter.m_scene, object);
        break;
    }
}

bool ManagedScriptRuntime::Impl::IsBindingCurrent(const ManagedScriptAdapter& adapter, const GameObject& object) const
{
    const auto found = instances.ownerBindings.find(adapter.InstanceId());
    if (found == instances.ownerBindings.end()) {
        return false;
    }
    const auto& cached = found->second;
    return cached.generation == adapter.Generation() && cached.ownerId == adapter.OwnerId()
        && cached.sceneLifetime == adapter.m_contextSceneGeneration && cached.objectId == adapter.m_objectId
        && cached.entity == adapter.m_contextEntity && cached.guid == object.instanceId
        && cached.scriptBirth == adapter.m_referenceBirth;
}

bool ManagedScriptRuntime::BindOwner(ManagedScriptAdapter& adapter)
{
    if (std::this_thread::get_id() != m_impl->loader.mainThread) {
        return false;
    }
    if (adapter.m_boundScene != adapter.m_scene || adapter.m_boundObject != adapter.m_gameObject) {
        m_impl->RebindContext(adapter);
    }
    GameObject* object = adapter.HasLiveContext() ? adapter.m_scene->GetGameObject(adapter.m_contextEntity) : nullptr;
    const bool cacheable = object && m_impl->loader.dispatch && !m_impl->calls.scope.callId && adapter.Generation() == m_impl->loader.generation;
    if (cacheable && m_impl->IsBindingCurrent(adapter, *object)) {
        return true;
    }
    const std::string guid = object ? object->instanceId : std::string{};
    const std::string binding = guid + '\n' + adapter.m_referenceBirth;
    auto request = InstanceRequest(ManagedBridgeOp::BIND_OWNER, adapter.Generation(), adapter.InstanceId(), adapter.OwnerId());
    request.integer = object ? std::bit_cast<int64_t>(adapter.m_objectId) : 0;
    request.callId = object ? adapter.m_contextSceneGeneration : 0;
    request.input = binding.data();
    request.inputBytes = static_cast<uint32_t>(binding.size());
    ManagedBridgeReply reply;
    const bool succeeded = Dispatch(request, reply);
    if (succeeded && cacheable) {
        const auto callbacks = m_impl->loader.applied.lifecycleCallbacks.find(adapter.m_typeName);
        const uint32_t presence = callbacks == m_impl->loader.applied.lifecycleCallbacks.end() ? 0U : callbacks->second;
        m_impl->instances.ownerBindings.insert_or_assign(adapter.InstanceId(), ManagedInstanceTable::OwnerBinding{adapter.Generation(), adapter.OwnerId(),
            adapter.m_contextSceneGeneration, adapter.m_objectId, adapter.m_contextEntity, guid, adapter.m_referenceBirth, presence});
    }
    return succeeded;
}

uint64_t ManagedScriptRuntime::ReferenceObjectId(Scene& scene, EntityID entity)
{
    if (std::this_thread::get_id() != m_impl->loader.mainThread) {
        return 0;
    }
    GameObject* object = scene.GetGameObject(entity);
    return object ? m_impl->instances.RegisterObject(scene, *object) : 0;
}

uint64_t ManagedScriptRuntime::ReferenceComponentLifetime(Scene& scene, EntityID entity, uint32_t kind)
{
    if (std::this_thread::get_id() != m_impl->loader.mainThread) {
        return 0;
    }
    GameObject* object = scene.GetGameObject(entity);
    if (!object || managed_detail::ManagedObjectControls::IsPendingComponentRemoval(*object, kind)) {
        return 0;
    }
    bool exists = false;
    uint64_t lifetime = 0;
    if (managed_detail::ManagedObjectControls::Component(*object, kind, ManagedBridgeOp::COMPONENT_READ, exists, &lifetime) != ManagedBridgeStatus::OK || !exists) {
        return 0;
    }
    return kind == 0 ? m_impl->instances.RegisterObject(scene, *object) : lifetime;
}

bool ManagedScriptRuntime::DispatchPrepared(ManagedScriptAdapter& adapter, ManagedBridgeRequest request,
                                          ManagedBridgeReply& reply, std::string* output)
{
    if (request.op != ManagedBridgeOp::WRITE_FIELD && request.op != ManagedBridgeOp::VALIDATE_FIELDS
        && request.op != ManagedBridgeOp::VALIDATE_REFERENCES
        && request.op != ManagedBridgeOp::RESTORE_RELOAD && request.op != ManagedBridgeOp::RESUME_INSTANCE
        && request.op != ManagedBridgeOp::RESOLVE_SAVED_COMPONENT_REFERENCES) {
        reply.status = ManagedBridgeStatus::INVALID_ARGUMENT;
        return false;
    }
    if (!BindOwner(adapter)) {
        return false;
    }
    auto* previous = m_impl->instances.preparation;
    m_impl->instances.preparation = &adapter;
    request.generation = adapter.Generation();
    request.instanceId = adapter.InstanceId();
    request.ownerId = adapter.OwnerId();
    request.callId = 0;
    const bool succeeded = Dispatch(request, reply, output);
    m_impl->instances.preparation = previous;
    return succeeded;
}

bool ManagedScriptRuntime::DispatchPreparedSettings(const std::vector<ManagedScriptAdapter*>& adapters,
    ManagedBridgeRequest request, ManagedBridgeReply& reply)
{
    if (!IsDispatchIdle() || (request.op != ManagedBridgeOp::PREPARE_SETTINGS && request.op != ManagedBridgeOp::PREPARE_SETTINGS_EDIT
        && request.op != ManagedBridgeOp::PREPARE_SETTINGS_ADOPTION) || adapters.empty()) {
        m_impl->diagnostic = "Settings preparation requires idle main-thread scope and a nonempty batch of exact targets.";
        reply.status = ManagedBridgeStatus::INVALID_SCOPE;
        return false;
    }
    std::unordered_set<uint64_t> identities;
    for (ManagedScriptAdapter* adapter : adapters) {
        if (!adapter || adapter->Generation() != request.generation || !identities.insert(adapter->InstanceId()).second || !BindOwner(*adapter)) {
            if (m_impl->diagnostic.empty()) {
                m_impl->diagnostic = "Settings preparation target identity is invalid or duplicated.";
            }
            reply.status = ManagedBridgeStatus::INVALID_ARGUMENT;
            return false;
        }
    }
    m_impl->instances.settingsPreparation = adapters;
    const bool succeeded = Dispatch(request, reply);
    m_impl->instances.settingsPreparation.clear();
    return succeeded;
}

bool ManagedScriptRuntime::ResolveReference(ManagedScriptAdapter& adapter, ScriptObjectReference& reference)
{
    reference.id = EntityID::INVALID;
    reference.sceneGeneration = 0;
    if (reference.guid.empty() || !adapter.HasLiveContext()) {
        return true;
    }
    reference.sceneGeneration = adapter.m_scene->GetRenderSceneGeneration();
    GameObject* match = nullptr;
    for (GameObject& object : adapter.m_scene->GameObjects()) {
        if (object.instanceId != reference.guid) {
            continue;
        }
        if (match) {
            m_impl->diagnostic = "GameObject GUID is ambiguous: " + reference.guid;
            return false;
        }
        match = &object;
    }
    if (match) {
        reference.id = match->GetID();
    }
    return true;
}

bool ManagedScriptRuntime::ResolveObjectId(ManagedScriptAdapter& adapter, uint64_t objectId, ScriptObjectReference& reference)
{
    reference.id = EntityID::INVALID;
    reference.sceneGeneration = 0;
    if (!adapter.HasLiveContext()) {
        return false;
    }
    reference.sceneGeneration = adapter.m_scene->GetRenderSceneGeneration();
    GameObject* object = m_impl->instances.ResolveObject(*adapter.m_scene, objectId);
    if (object && object->instanceId == reference.guid) {
        reference.id = object->GetID();
    }
    return true;
}

bool ManagedScriptRuntime::RestoreSettingsToml(ManagedScriptAdapter& adapter, std::string_view fieldsToml)
{
    SerializedScriptData saved{adapter.GetTypeName(), std::string(fieldsToml), adapter.enabled};
    std::vector<ManagedFieldValue> values;
    if (!managed_detail::ReadSavedFields(saved, adapter.Fields(), values)) {
        m_impl->diagnostic = "Managed saved fields do not match the candidate schema.";
        return false;
    }
    return managed_detail::RestoreFields(*this, adapter, adapter.Fields(), values);
}

bool ManagedScriptRuntime::RebindSceneReferences(Scene& scene)
{
    for (EntityID entity : scene.GetEntities<ScriptComponent>()) {
        auto* component = scene.GetComponent<ScriptComponent>(entity);
        if (!component) {
            continue;
        }
        for (auto& entry : component->scripts) {
            auto* adapter = FindAdapter(entry.script.get());
            if (!adapter) {
                continue;
            }
            if (!BindOwner(*adapter)) {
                return false;
            }
            std::vector<ManagedFieldValue> values;
            if (!adapter->CaptureFields(values)) {
                return false;
            }
            std::erase_if(values, [](const ManagedFieldValue& value) {
                return value.value.valueKind != ManagedValueKind::GAME_OBJECT && value.value.valueKind != ManagedValueKind::GAME_OBJECT_ARRAY
                    && value.value.valueKind != ManagedValueKind::STRUCTURED;
            });
            if (!managed_detail::RestoreFields(*this, *adapter, adapter->Fields(), values)) {
                return false;
            }
        }
    }
    for (EntityID entity : scene.GetEntities<ScriptComponent>())
        if (auto* component = scene.GetComponent<ScriptComponent>(entity))
            for (auto& entry : component->scripts)
                if (auto* adapter = FindAdapter(entry.script.get()); adapter && !adapter->ResolveSavedComponentReferences()) {
                    return false;
                }
    return true;
}

bool ManagedScriptRuntime::QueryCandidateTypeField(uint64_t generation, uint32_t index, uint32_t flags,
    uint32_t declaredTypes, std::string& text, ManagedBridgeReply& reply)
{
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::GET_TYPE;
    request.generation = generation;
    request.index = index;
    request.flags = flags;
    return Dispatch(request, reply, &text) && reply.index == declaredTypes;
}

bool ManagedScriptRuntime::LoadCandidateTypeDetails(uint64_t generation, uint32_t index, const std::string& type,
    uint32_t declaredTypes, const ManagedBridgeReply& typeReply)
{
    // GET_TYPE flags=0 の bit 1 は gizmo presence の対応を表し、Integer の bit 0/1 が通常/選択 callback。
    if ((typeReply.flags & TYPE_GIZMO_METADATA_FLAG) != 0) {
        if (typeReply.integer < 0 || typeReply.integer > GIZMO_CALLBACK_MASK) {
            Retire(generation);
            return false;
        }
        m_impl->loader.candidate.gizmoCallbacks.emplace(type, static_cast<uint32_t>(typeReply.integer));
    }
    if ((typeReply.flags & TYPE_LIFECYCLE_METADATA_FLAG) != 0) {
        m_impl->loader.candidate.lifecycleCallbacks.emplace(type, typeReply.flags & (TYPE_LIFECYCLE_METADATA_FLAG | LIFECYCLE_CALLBACK_MASK));
    }

    // 型ごとに、ソース名・ソース・スキーマ・要件を順に問い合わせて、候補へ保存する。
    ManagedBridgeReply reply;
    std::string sourceName;
    if (!QueryCandidateTypeField(generation, index, 1, declaredTypes, sourceName, reply) || sourceName.empty()) {
        Retire(generation);
        return false;
    }
    m_impl->loader.candidate.sourceNames.emplace(type, std::move(sourceName));
    std::string sourceJson;
    if (!QueryCandidateTypeField(generation, index, 2, declaredTypes, sourceJson, reply)) {
        Retire(generation);
        return false;
    }
    m_impl->loader.candidate.sources.emplace(type, std::move(sourceJson));
    std::string schemaJson;
    if (!QueryCandidateTypeField(generation, index, 3, declaredTypes, schemaJson, reply)) {
        Retire(generation);
        return false;
    }
    m_impl->loader.candidate.schemas.emplace(type, std::move(schemaJson));

    // 要件から、実行順と必須のコンポーネントの一覧を取り出す。
    std::string requirements;
    if (!QueryCandidateTypeField(generation, index, 4, declaredTypes, requirements, reply)
        || reply.integer < std::numeric_limits<int>::min() || reply.integer > std::numeric_limits<int>::max()) {
        Retire(generation);
        return false;
    }
    m_impl->loader.candidate.executionOrders.emplace(type, static_cast<int>(reply.integer));
    std::vector<std::string> required;
    std::istringstream lines(requirements);
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty()) {
            required.push_back(std::move(line));
        }
    }
    m_impl->loader.candidate.requiredComponents.emplace(type, std::move(required));
    return true;
}

bool ManagedScriptRuntime::LoadCandidateType(uint64_t generation, uint32_t index, uint32_t& declaredTypes,
    std::vector<std::string>& types, bool& finished)
{
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::GET_TYPE;
    request.generation = generation;
    request.index = index;
    ManagedBridgeReply reply;
    std::string type;
    if (!Dispatch(request, reply, &type)) {
        // 型が 1 つも宣言されていない候補は、型の問い合わせをここで終える。
        finished = reply.status == ManagedBridgeStatus::NOT_FOUND && index == 0 && reply.index == 0;
        if (!finished) {
            Retire(generation);
        }
        return finished;
    }
    if (index == 0) {
        declaredTypes = reply.index;
    }
    // 件数は Host の Int32 リスト表現に由来し、型の総数を制限する仕様値ではない。検証済みの終端まで、すべての応答で件数が一致する必要がある。
    if (type.empty() || declaredTypes == 0 || declaredTypes > static_cast<uint32_t>(std::numeric_limits<int>::max()) || reply.index != declaredTypes || index >= declaredTypes) {
        Retire(generation);
        return false;
    }
    if (!type.starts_with("cs:") && !type.starts_with(kTypePrefix)) {
        m_impl->diagnostic = "Managed Script type key conflicts with an existing registration: " + type;
        const std::string diagnostic = m_impl->diagnostic;
        Retire(generation);
        m_impl->diagnostic = diagnostic;
        return false;
    }
    types.push_back(type);
    m_impl->loader.candidate.executeAlways.insert_or_assign(type, (reply.flags & 1U) != 0);
    finished = index + 1 >= reply.index;
    return LoadCandidateTypeDetails(generation, index, type, declaredTypes, reply);
}

bool ManagedScriptRuntime::LoadCandidate(const std::filesystem::path& path, uint64_t& generation,
                                       std::vector<std::string>& types, bool internalMode)
{
    // 前回の収集を終了扱いにし、候補のアセンブリを絶対パスへ直して実在を確かめる。
    m_impl->loader.collectionPending = false;
    if (!m_impl->loader.dispatch) {
        m_impl->diagnostic = "Managed Host has not been initialized.";
        return false;
    }
    std::error_code error;
    const auto absolute = std::filesystem::absolute(path, error);
    if (error || !std::filesystem::is_regular_file(absolute, error)) {
        m_impl->diagnostic = "Managed game assembly was not found: " + path.generic_string();
        return false;
    }
    const auto utf8Path = absolute.u8string();
    const std::string input(utf8Path.begin(), utf8Path.end());
    // 読み込み要求を Managed 側へ送り、世代が一致する応答だけを受け付ける。
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::LOAD_CANDIDATE;
    request.generation = m_impl->loader.nextGeneration++;
    request.flags = internalMode ? 1U : 0U;
    request.input = input.data();
    request.inputBytes = static_cast<uint32_t>(input.size());
    ManagedBridgeReply reply;
    if (!Dispatch(request, reply)) {
        m_impl->loader.collectionPending = reply.status == ManagedBridgeStatus::COLLECTION_PENDING;
        return false;
    }
    generation = reply.generation;
    if (!generation || generation != request.generation) {
        m_impl->diagnostic = "Managed Host returned an invalid candidate generation.";
        return false;
    }
    // 宣言された型を 1 つずつ問い合わせ、候補の型の表を作り直す。
    m_impl->loader.candidate.ClearTables();
    uint32_t declaredTypes = 0;
    bool finished = false;
    for (uint32_t index = 0; !finished; ++index) {
        if (!LoadCandidateType(generation, index, declaredTypes, types, finished)) {
            return false;
        }
    }
    // 診断を取得して保存し、候補のアセンブリを確定する。
    request = {};
    request.op = ManagedBridgeOp::GET_DIAGNOSTICS;
    request.generation = generation;
    std::string diagnostics;
    if (!Dispatch(request, reply, &diagnostics)) {
        Retire(generation);
        return false;
    }
    m_impl->diagnostic = std::move(diagnostics);
    m_impl->loader.candidate.assemblyPath = absolute;
    m_impl->loader.candidate.internalMode = internalMode;
    return true;
}

bool ManagedScriptRuntime::Publish(uint64_t generation, const std::vector<std::string>& types)
{
    for (const auto& type : types) {
        const auto name = m_impl->loader.candidate.sourceNames.find(type);
        if (name == m_impl->loader.candidate.sourceNames.end()) {
            m_impl->diagnostic = "Managed candidate registration conflicts with an existing type: " + type;
            return false;
        }
    }
    const auto registerType = [this](const std::string& type, const std::string& sourceName) {
        return ScriptFactory::RegisterManaged(type, [this, type](const std::string& savedScriptId) { return CreateAdapter(type, savedScriptId); })
            && ScriptFactory::SetDisplayName(type, sourceName)
            && ScriptFactory::RegisterAlias(std::string(kTypePrefix) + sourceName, type);
    };
    ScriptFactory::UnregisterManaged();
    for (const auto& type : types) {
        if (!registerType(type, m_impl->loader.candidate.sourceNames.at(type))) {
            ScriptFactory::UnregisterManaged();
            for (const auto& previous : m_impl->loader.applied.types)
                if (!registerType(previous, m_impl->loader.applied.sourceNames.at(previous)))
                    FBZZ_LOG_ERROR("Managed previous factory registration could not be restored: %s", previous.c_str());
            m_impl->diagnostic = "Managed candidate registration failed: " + type;
            return false;
        }
    }
    m_impl->loader.CommitCandidate(generation, types);
    return true;
}

uint64_t ManagedScriptRuntime::RetainAppliedGeneration()
{
    const uint64_t generation = m_impl->loader.generation;
    if (!generation || !IsDispatchIdle()) {
        m_impl->diagnostic = "Generation retention requires an applied generation at an idle main-thread boundary.";
        return 0;
    }
    auto request = InstanceRequest(ManagedBridgeOp::RETAIN_GENERATION, generation, 0, 0);
    ManagedBridgeReply reply;
    if (!Dispatch(request, reply)) {
        return 0;
    }
    ++m_impl->loader.generationLeases[generation];
    return generation;
}

bool ManagedScriptRuntime::ActivateRetainedGeneration(uint64_t generation)
{
    if (!generation || !IsDispatchIdle() || !m_impl->loader.generationLeases.contains(generation)) {
        m_impl->diagnostic = "Generation activation requires an owned retained generation at an idle main-thread boundary.";
        return false;
    }
    const auto found = m_impl->loader.generationMetadata.find(generation);
    if (found == m_impl->loader.generationMetadata.end()) {
        m_impl->diagnostic = "Retained generation metadata is absent.";
        return false;
    }
    if (generation == m_impl->loader.generation) {
        return true;
    }
    const uint64_t previousGeneration = m_impl->loader.generation;
    // 保持世代の記録を候補として確定させるため、いまの候補を退避してから差し替え、確定後に戻す。
    auto savedCandidate = std::move(m_impl->loader.candidate);
    const auto metadata = found->second;
    m_impl->loader.candidate = metadata;
    const bool activated = Publish(generation, metadata.types);
    m_impl->loader.candidate = std::move(savedCandidate);
    if (activated) {
        Retire(previousGeneration);
    }
    return activated;
}

bool ManagedScriptRuntime::ForkRetainedGenerationForPlay(uint64_t originalGeneration)
{
    if (!IsDispatchIdle() || originalGeneration != m_impl->loader.generation || !m_impl->loader.generationLeases.contains(originalGeneration)) {
        m_impl->diagnostic = "Play generation fork requires the active retained Edit generation at an idle boundary.";
        return false;
    }
    const auto found = m_impl->loader.generationMetadata.find(originalGeneration);
    if (found == m_impl->loader.generationMetadata.end() || found->second.assemblyPath.empty()) {
        m_impl->diagnostic = "Retained Edit assembly metadata is unavailable.";
        return false;
    }
    const auto assemblyPath = found->second.assemblyPath;
    const bool internalMode = found->second.internalMode;
    uint64_t generation = 0;
    std::vector<std::string> types;
    if (!LoadCandidate(assemblyPath, generation, types, internalMode)) {
        return false;
    }
    if (!Publish(generation, types)) {
        Retire(generation);
        return false;
    }
    return true;
}

void ManagedScriptRuntime::ReleaseRetainedGeneration(uint64_t generation)
{
    if (!IsDispatchIdle()) {
        m_impl->diagnostic = "Generation lease release requires an idle main-thread boundary.";
        return;
    }
    const auto lease = m_impl->loader.generationLeases.find(generation);
    if (lease == m_impl->loader.generationLeases.end()) {
        m_impl->diagnostic = "Generation has no owned native lease to release.";
        return;
    }
    auto request = InstanceRequest(ManagedBridgeOp::RELEASE_GENERATION, generation, 0, 0);
    ManagedBridgeReply reply;
    if (!Dispatch(request, reply)) {
        return;
    }
    if (--lease->second == 0) {
        m_impl->loader.generationLeases.erase(lease);
    }
    Retire(generation);
}

bool ManagedScriptRuntime::Load(const std::filesystem::path& gameAssemblyPath, bool internalMode)
{
    m_impl->loader.collectionPending = false;
    if (IsLoaded()) {
        m_impl->diagnostic = "Use Reload with the active Scene to replace a managed assembly.";
        return false;
    }
    uint64_t generation = 0;
    std::vector<std::string> types;
    if (!LoadCandidate(gameAssemblyPath, generation, types, internalMode)) {
        return false;
    }
    if (!Publish(generation, types)) {
        Retire(generation);
        return false;
    }
    return true;
}

std::unique_ptr<Script> ManagedScriptRuntime::CreateAdapter(const std::string& typeName, const std::string& savedScriptId)
{
    const uint64_t owner = m_impl->instances.nextOwner++;
    auto request = InstanceRequest(ManagedBridgeOp::CREATE, m_impl->loader.generation, 0, owner);
    const std::string creation = typeName + '\n' + savedScriptId;
    request.input = creation.data();
    request.inputBytes = static_cast<uint32_t>(creation.size());
    ManagedBridgeReply reply;
    if (!Dispatch(request, reply)) {
        return nullptr;
    }
    auto adapter = std::make_unique<ManagedScriptAdapter>(*this,
        ManagedScriptIdentity{typeName, m_impl->loader.generation, reply.instanceId, owner, m_impl->loader.applied.executeAlways[typeName], savedScriptId});
    adapter->m_executionOrder = m_impl->loader.applied.executionOrders.at(typeName);
    adapter->m_requiredComponents = m_impl->loader.applied.requiredComponents.at(typeName);
    m_impl->instances.AddAdapter(owner, adapter.get());
    if (!adapter->InitializeFields()) {
        return nullptr;
    }
    return adapter;
}

void ManagedScriptRuntime::Retire(uint64_t generation)
{
    if (!generation || generation == m_impl->loader.generation) {
        return;
    }
    if (m_impl->loader.generationLeases.contains(generation) || m_impl->instances.HasAdapterOfGeneration(generation)) {
        m_impl->loader.deferredRetirements.insert(generation);
        return;
    }
    m_impl->bridges.servicesBridge.RetireGeneration(generation);
    m_impl->bridges.batchTransfers.RetireGeneration(generation);
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::RETIRE_GENERATION;
    request.generation = generation;
    ManagedBridgeReply reply;
    if (Dispatch(request, reply)) {
        m_impl->loader.deferredRetirements.erase(generation);
        m_impl->loader.generationMetadata.erase(generation);
    }
}

void ManagedScriptRuntime::Release(ManagedScriptAdapter& adapter)
{
    m_impl->instances.ownerBindings.erase(adapter.InstanceId());
    ReleaseOwnedObjects(adapter);
    const uint64_t generation = adapter.m_generation;
    const uint64_t instance = adapter.m_instanceId;
    if (adapter.m_instanceId) {
        auto request = InstanceRequest(ManagedBridgeOp::RELEASE_INSTANCE, adapter.m_generation, adapter.m_instanceId, adapter.m_ownerId);
        ManagedBridgeReply reply;
        Dispatch(request, reply);
        adapter.m_instanceId = 0;
    }
    m_impl->instances.failedCallbackInstances.erase(instance);
    m_impl->instances.adapters.erase(adapter.m_ownerId);
    m_impl->instances.adapterLookup.erase(&adapter);
    if (generation != m_impl->loader.generation && m_impl->loader.deferredRetirements.contains(generation)
        && !m_impl->instances.HasAdapterOfGeneration(generation)) {
        Retire(generation);
    }
}

void ManagedScriptRuntime::ReleaseOwnedObjects(ManagedScriptAdapter& adapter)
{
    m_impl->bridges.servicesBridge.CancelOwner(adapter.OwnerId(), adapter.HasLiveContext() ? &adapter : nullptr);
    m_impl->bridges.batchTransfers.CancelOwner(adapter.OwnerId());
    const auto found = m_impl->instances.ownedObjects.find(adapter.OwnerId());
    if (found == m_impl->instances.ownedObjects.end()) {
        return;
    }
    if (adapter.HasLiveContext() && found->second.scene == adapter.m_scene
        && found->second.lifetime == adapter.m_scene->GetRenderSceneGeneration())
        for (EntityID entity : found->second.entities)
            if (GameObject* object = adapter.m_scene->GetGameObject(entity)) {
                GameObject::Destroy(*object);
            }
    m_impl->instances.ownedObjects.erase(found);
}

bool ManagedScriptRuntime::Reload(Scene& scene, const std::filesystem::path& gameAssemblyPath, bool internalMode)
{
    // 段階の実体は ReloadTransaction。ここは取引の生成と実行だけを行う。
    ReloadTransaction transaction(*this, scene, internalMode);
    return transaction.Run(gameAssemblyPath);
}

void ManagedScriptRuntime::Unload(Scene* scene)
{
    m_impl->loader.collectionPending = false;
    if (scene) {
        for (EntityID entity : scene->GetEntities<ScriptComponent>()) {
            auto* component = scene->GetComponent<ScriptComponent>(entity);
            if (!component) {
                continue;
            }
            for (auto& entry : component->scripts) {
                ManagedScriptAdapter* adapter = FindAdapter(entry.script.get());
                if (!adapter) {
                    continue;
                }
                toml::table table;
                util::TomlWriteReflector reflector(table);
                adapter->Reflect(reflector);
                managed_detail::PreserveUnknownFields(*adapter, entry.serialized ? entry.serialized->fieldsToml : std::string{}, table);
                std::ostringstream text;
                text << table;
                entry.serialized = std::make_unique<SerializedScriptData>(SerializedScriptData{adapter->m_typeName, text.str(), adapter->enabled, entry.savedScriptId});
                entry.script.reset();
                entry.m_awoken = false;
                entry.m_started = false;
            }
        }
    }
    ScriptFactory::UnregisterManaged();
    const uint64_t generation = m_impl->loader.generation;
    m_impl->loader.generation = 0;
    m_impl->loader.applied.types.clear();
    m_impl->loader.applied.ClearTables();
    if (m_impl->instances.HasAdapterOfGeneration(generation)) {
        m_impl->loader.deferredRetirements.insert(generation);
    }
    else {
        Retire(generation);
    }
}

bool ManagedScriptRuntime::Shutdown()
{
    m_impl->loader.collectionPending = false;
    if (std::this_thread::get_id() != m_impl->loader.mainThread || m_impl->calls.scope.callId
        || m_impl->loader.generation || !m_impl->instances.adapters.empty() || !m_impl->loader.generationLeases.empty()) {
        m_impl->diagnostic = "Managed Host shutdown requires an idle main thread and all project generations/Adapters unloaded.";
        return false;
    }
    if (!m_impl->loader.dispatch) {
        return true;
    }
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::SHUTDOWN;
    ManagedBridgeReply reply;
    if (!Dispatch(request, reply)) {
        return false;
    }
    m_impl->loader.dispatch = nullptr;
    m_impl->loader.candidate.executeAlways.clear();
    m_impl->loader.candidate.sourceNames.clear();
    m_impl->loader.candidate.sources.clear();
    m_impl->loader.deferredRetirements.clear();
    m_impl->loader.candidate.gizmoCallbacks.clear();
    m_impl->loader.candidate.lifecycleCallbacks.clear();
    m_impl->instances.objects.Clear();
    m_impl->diagnostic.clear();
    return true;
}


}
