/// @file    ManagedStoreTransfers.cpp
/// @brief   owner/call/store revision の検証・strict UTF8 と未公開 string の所有移送。
/// @author  Hasegawa Jin
/// @date    2026-10-05
#include "ManagedStoreTransfers.hpp"
#include "../../Interop/ManagedPacketRead.hpp"
#include "../../Interop/ManagedUtf8.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include <Engine/Application.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Util/Files/SaveStore.hpp>
#include <limits>
#include <cstring>
#include <unordered_map>

namespace fbzz::scene::managed_detail {
namespace {
/// @brief Save と Config が共有する selector の列挙。Save と Config は同じ番号・同じ属性を宣言する (ManagedServiceSelectorsTests で照合)。
using StoreSelector = SaveSelector;

/// @brief 転送の selector が、契約の実行条件 (Play 中だけ) を満たしているかを返す。
/// @param[in] request 受け取った要求。
/// @return 宣言があり、実行条件を満たしていれば true。
bool IsTransferScopeAllowed(const ManagedBridgeRequest& request)
{
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    return info && IsManagedSelectorScopeAllowed(info->scope, false);
}

util::SaveStore& Store(ManagedBridgeOp operation)
{
    auto& app = core::Application::Get();
    return operation == ManagedBridgeOp::SERVICE_CONFIG ? app.GetConfigStore() : app.GetSaveStore();
}
/// @brief 受信中の転送 1 件。
struct StoreReception {
    ManagedBridgeOp store;
    uint64_t generation, instance, owner, call, scene, revision, expected;
    EntityID entity;
    std::string key, path, bytes, type, schema;
    ManagedUtf8Validator utf8; ///< 保存文字列をチャンク間で連続して検証する状態。
};
/// @brief 受信中の転送の表。
struct StoreState {
    uint64_t next = 1;                                      ///< 次に発行する転送のトークン。
    std::unordered_map<uint64_t, StoreReception> receptions; ///< トークンから受信への表。
};
/// @brief 受信を破棄して INVALID_ARGUMENT を返す。
ManagedBridgeStatus DropReception(StoreState& state, uint64_t token)
{
    state.receptions.erase(token);
    return ManagedBridgeStatus::INVALID_ARGUMENT;
}
/// @brief チャンクを検証して受信の末尾へ追記する。受信済みのバイト数を result.integer へ書く。
ManagedBridgeStatus ReceiveStoreChunk(StoreState& state, uint64_t token, std::string_view bytes, size_t position, ManagedServiceResult& result)
{
    auto& reception = state.receptions.find(token)->second;
    uint64_t offset = 0;
    uint32_t count = 0, reserved = 0;
    if (!ReadManagedValue(bytes, position, offset) || !ReadManagedValue(bytes, position, count) || !ReadManagedValue(bytes, position, reserved)
        || reserved || !count || count > 65536U - 24U || bytes.size() - position != count || offset != reception.bytes.size()
        || offset > reception.expected || count > reception.expected - offset) {
        return DropReception(state, token);
    }
    auto next = reception.utf8;
    if (!next.Push(bytes.substr(position))) {
        return DropReception(state, token);
    }
    reception.bytes.append(bytes.substr(position));
    reception.utf8 = next;
    result = {};
    result.integer = static_cast<int64_t>(reception.bytes.size());
    return ManagedBridgeStatus::OK;
}
/// @brief 受信を確定して Store へ値を書く。成功なら result.integer に 1 を書く。
ManagedBridgeStatus CommitStoreTransfer(StoreState& state, uint64_t token, util::SaveStore& store, ManagedServiceResult& result)
{
    auto& reception = state.receptions.find(token)->second;
    if (reception.bytes.size() != reception.expected || !reception.utf8.IsComplete()) {
        return DropReception(state, token);
    }
    const bool committed = reception.type.empty()
        ? store.CommitString(reception.key, std::move(reception.bytes), reception.revision, reception.path)
        : store.CommitDocument(reception.key, std::move(reception.type), std::move(reception.schema), std::move(reception.bytes), reception.revision, reception.path);
    state.receptions.erase(token);
    if (!committed) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = {};
    result.integer = 1;
    return ManagedBridgeStatus::OK;
}
/// @brief 受信を検証した後の操作 (取り消し・チャンク・確定) を振り分ける。
ManagedBridgeStatus RunStoreOperation(StoreState& state, uint64_t token, const ManagedBridgeRequest& request, std::string_view bytes, size_t position,
    ManagedServiceResult& result)
{
    auto& store = Store(request.op);
    if (request.index == SelectorNumber(StoreSelector::CANCEL_TRANSFER)) {
        if (bytes.size() != 8) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        state.receptions.erase(token);
        result = {};
        return ManagedBridgeStatus::OK;
    }
    if (request.index == SelectorNumber(StoreSelector::SEND_TRANSFER_CHUNK)) {
        return ReceiveStoreChunk(state, token, bytes, position, result);
    }
    if (request.index != SelectorNumber(StoreSelector::COMMIT_TRANSFER) || bytes.size() != 8) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return CommitStoreTransfer(state, token, store, result);
}
} // namespace
struct ManagedStoreTransfers::Impl : StoreState { };
ManagedStoreTransfers::ManagedStoreTransfers() : m_impl(std::make_unique<Impl>()) {}
ManagedStoreTransfers::~ManagedStoreTransfers() = default;
/// @brief 文字列か文書の転送を始める。受信の記録を作り、トークンを result.integer へ書く。
ManagedBridgeStatus ManagedStoreTransfers::Begin(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const auto& request = call.request;
    const auto& text = call.text;
    if (!IsTransferScopeAllowed(request) || !request.callId || !request.ownerId || !request.instanceId || !request.generation) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const bool document = request.index == SelectorNumber(StoreSelector::BEGIN_DOCUMENT_TRANSFER);
    if (request.flags || call.integer < 0 || !call.values.empty() || text.size() != (document ? 3U : 1U) || text[0].empty()
        || text[0].find('\0') != std::string::npos) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (document && (text[1].empty() || text[2].empty() || text[1].find('\0') != std::string::npos || text[2].find('\0') != std::string::npos)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (m_impl->receptions.size() >= 32 || m_impl->next > static_cast<uint64_t>(INT64_MAX)) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    auto& store = Store(request.op);
    StoreReception reception{request.op, request.generation, request.instanceId, request.ownerId, request.callId,
        call.scene.GetRenderSceneGeneration(), store.GetRevision(), static_cast<uint64_t>(call.integer), call.target.GetID(),
        text[0], store.GetPath(), {}, document ? text[1] : std::string{}, document ? text[2] : std::string{}, {}};
    if (reception.expected > reception.bytes.max_size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    reception.bytes.reserve(static_cast<size_t>(reception.expected));
    const uint64_t token = m_impl->next++;
    m_impl->receptions.emplace(token, std::move(reception));
    result = {};
    result.integer = static_cast<int64_t>(token);
    return ManagedBridgeStatus::OK;
}
/// @brief 転送の続き (チャンク・確定・取り消し) を、トークンと所有者を検査してから処理する。
ManagedBridgeStatus ManagedStoreTransfers::Run(Scene& scene, GameObject& target, const ManagedBridgeRequest& request, ManagedServiceResult& result)
{
    if (!IsTransferScopeAllowed(request) || request.flags || !request.input || request.inputBytes < 8) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    std::string_view bytes(request.input, request.inputBytes);
    size_t position = 0;
    uint64_t token = 0;
    if (!ReadManagedValue(bytes, position, token)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = m_impl->receptions.find(token);
    if (found == m_impl->receptions.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto& reception = found->second;
    const bool owned = reception.owner == request.ownerId && reception.instance == request.instanceId && reception.generation == request.generation
        && reception.call == request.callId && reception.scene == scene.GetRenderSceneGeneration() && reception.entity == target.GetID()
        && reception.store == request.op;
    if (!owned) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    auto& store = Store(request.op);
    if (store.GetRevision() != reception.revision || store.GetPath() != reception.path) {
        return DropReception(*m_impl, token);
    }
    return RunStoreOperation(*m_impl, token, request, bytes, position, result);
}
void ManagedStoreTransfers::CancelOwner(uint64_t owner)
{
    std::erase_if(m_impl->receptions, [owner](const auto& entry) { return entry.second.owner == owner; });
}
void ManagedStoreTransfers::RetireGeneration(uint64_t generation)
{
    std::erase_if(m_impl->receptions, [generation](const auto& entry) { return entry.second.generation == generation; });
}
void ManagedStoreTransfers::EndCall(uint64_t call)
{
    std::erase_if(m_impl->receptions, [call](const auto& entry) { return entry.second.call == call; });
}
} // namespace fbzz::scene::managed_detail
