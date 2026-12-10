/// @file    ManagedJointTransfers.cpp
/// @brief   全 chain targets の検証後だけ既存 Joint row を変更する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedJointTransfers.hpp"
#include "ManagedJointService.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServicesBridge.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Physics/JointComponent.hpp>
#include <charconv>
#include <cmath>
#include <cstring>
#include <unordered_map>
namespace fbzz::scene::managed_detail {
namespace {
/// @brief 転送の selector が、契約の実行条件 (Play 中の固定更新だけ) を満たしているかを返す。
/// @param[in] request 受け取った要求。
/// @param[in] fixed 固定更新の中の呼び出しなら true。
/// @return 宣言があり、実行条件を満たしていれば true。
bool IsTransferScopeAllowed(const ManagedBridgeRequest& request, bool fixed)
{
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    return info && IsManagedSelectorScopeAllowed(info->scope, fixed);
}
/// @brief 転送中の Joint の鎖 1 件。
struct JointRecord {
    uint64_t owner, generation, instance, call, scene, birth;
    EntityID entity;
    uint32_t expected, iterations;
    float distance;
    std::vector<uint64_t> targets;
};
/// @brief 転送の記録の表。
struct JointState {
    std::unordered_map<uint64_t, JointRecord> records; ///< トークンから記録への表。
    uint64_t next = 1;                                  ///< 次に発行する転送のトークン。
};
/// @brief 記録を破棄して status を返す。
ManagedBridgeStatus DropRecord(JointState& state, uint64_t token, ManagedBridgeStatus status)
{
    state.records.erase(token);
    return status;
}
/// @brief 鎖に使う対象をチャンク単位で記録へ追加する。追加後の対象の数を result.integer へ書く。
ManagedBridgeStatus SendChainChunk(JointState& state, uint64_t token, const ManagedBridgeRequest& request, ManagedServiceResult& result)
{
    JointRecord& record = state.records.find(token)->second;
    uint64_t offset = 0;
    uint32_t count = 0, reserved = 0;
    if (request.inputBytes < 24) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    std::memcpy(&offset, request.input + 8, 8);
    std::memcpy(&count, request.input + 16, 4);
    std::memcpy(&reserved, request.input + 20, 4);
    if (reserved || !count || request.inputBytes > kManagedBatchPacketMaxBytes || offset != record.targets.size() || count > record.expected - record.targets.size() || request.inputBytes != 24ULL + static_cast<uint64_t>(count) * 16) {
        return DropRecord(state, token, ManagedBridgeStatus::INVALID_ARGUMENT);
    }
    for (uint32_t index = 0; index < count; ++index) {
        uint64_t id = 0, lifetime = 0;
        std::memcpy(&id, request.input + 24 + static_cast<size_t>(index) * 16, 8);
        std::memcpy(&lifetime, request.input + 32 + static_cast<size_t>(index) * 16, 8);
        if (!id || lifetime != record.scene) {
            return DropRecord(state, token, ManagedBridgeStatus::SCENE_MISMATCH);
        }
    }
    for (uint32_t index = 0; index < count; ++index) {
        uint64_t id = 0;
        std::memcpy(&id, request.input + 24 + static_cast<size_t>(index) * 16, 8);
        record.targets.push_back(id);
    }
    result = {};
    result.integer = static_cast<int64_t>(record.targets.size());
    return ManagedBridgeStatus::OK;
}
/// @brief 集めた対象から鎖を組み、検証できたときだけ Component へ反映する。反映できたかを result.integer へ書く。
ManagedBridgeStatus CommitChain(JointState& state, uint64_t token, const ManagedJointTransfers::ChainCall& chain, JointComponent& row, ManagedServiceResult& result)
{
    JointRecord& record = state.records.find(token)->second;
    if (chain.request.index != SelectorNumber(JointSelector::COMMIT_CHAIN) || chain.request.inputBytes != 8
        || record.targets.size() != record.expected || !chain.resolver) {
        return DropRecord(state, token, ManagedBridgeStatus::INVALID_ARGUMENT);
    }
    std::vector<GameObject*> targets;
    targets.reserve(record.targets.size());
    for (uint64_t id : record.targets) {
        GameObject* object = nullptr;
        const auto status = chain.resolver(chain.context, id, object);
        if (status != ManagedBridgeStatus::OK) {
            return DropRecord(state, token, status);
        }
        targets.push_back(object);
    }
    JointComponent candidate = row;
    const bool valid = PrepareJointChain(chain.scene, chain.target, targets, record.distance, record.iterations, candidate);
    if (valid) {
        row = std::move(candidate);
    }
    state.records.erase(token);
    result = {};
    result.integer = valid;
    return ManagedBridgeStatus::OK;
}
} // namespace
struct ManagedJointTransfers::Impl : JointState { };
ManagedJointTransfers::ManagedJointTransfers() : m_impl(std::make_unique<Impl>()) {}
ManagedJointTransfers::~ManagedJointTransfers() = default;
/// @brief Joint の鎖の転送を始める。記録を作り、トークンを result.integer へ書く。
ManagedBridgeStatus ManagedJointTransfers::Begin(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const auto& request = call.request;
    const auto& text = call.text;
    if (!IsTransferScopeAllowed(request, call.fixedUpdate) || request.flags || !request.ownerId || !request.instanceId || !request.generation || !request.callId) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const int64_t count = call.integer;
    if (count < 1 || count > UINT32_MAX || call.values.size() != 1 || !std::isfinite(call.values[0]) || text.size() != 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    uint32_t iterations = 0;
    const auto parsed = std::from_chars(text[0].data(), text[0].data() + text[0].size(), iterations);
    if (parsed.ec != std::errc{} || parsed.ptr != text[0].data() + text[0].size() || !iterations || iterations > INT32_MAX) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    GameObject& target = call.target;
    if (!target.GetComponent<JointComponent>() || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::JOINT))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (m_impl->records.size() >= 32 || m_impl->next > INT64_MAX) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    JointRecord record{request.ownerId, request.generation, request.instanceId, request.callId, call.scene.GetRenderSceneGeneration(),
        call.scene.GetComponentLifetime<JointComponent>(target.GetID()), target.GetID(), static_cast<uint32_t>(count), iterations, call.values[0], {}};
    record.targets.reserve(static_cast<size_t>(count));
    const uint64_t token = m_impl->next++;
    m_impl->records.emplace(token, std::move(record));
    result = {};
    result.integer = static_cast<int64_t>(token);
    return ManagedBridgeStatus::OK;
}
/// @brief 鎖の転送の続き (チャンク・確定・取り消し) を、トークンと対象を検査してから処理する。
ManagedBridgeStatus ManagedJointTransfers::Run(const ChainCall& chain, ManagedServiceResult& result)
{
    const auto& request = chain.request;
    // 呼び出しの範囲と入力の大きさを検査する。
    if (!IsTransferScopeAllowed(request, chain.fixed) || request.flags || !request.input || request.inputBytes < 8) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 先頭 8 バイトの転送トークンから記録を引き、呼び出し元と対象が一致することを確かめる。
    uint64_t token = 0;
    std::memcpy(&token, request.input, 8);
    const auto found = m_impl->records.find(token);
    if (found == m_impl->records.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto& record = found->second;
    if (record.owner != request.ownerId || record.generation != request.generation || record.instance != request.instanceId || record.call != request.callId
        || record.scene != chain.scene.GetRenderSceneGeneration() || record.entity != chain.target.GetID()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 対象の JointComponent を確かめる。
    auto* row = chain.target.GetComponent<JointComponent>();
    if (!row || ManagedObjectControls::IsPendingComponentRemoval(chain.target, static_cast<uint32_t>(ManagedNativeComponentKind::JOINT))
        || chain.scene.GetComponentLifetime<JointComponent>(chain.target.GetID()) != record.birth) {
        return DropRecord(*m_impl, token, ManagedBridgeStatus::NOT_FOUND);
    }
    if (request.index == SelectorNumber(JointSelector::CANCEL_CHAIN)) {
        if (request.inputBytes != 8) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        m_impl->records.erase(found);
        result = {};
        return ManagedBridgeStatus::OK;
    }
    if (request.index == SelectorNumber(JointSelector::SEND_CHAIN_CHUNK)) {
        return SendChainChunk(*m_impl, token, request, result);
    }
    return CommitChain(*m_impl, token, chain, *row, result);
}
void ManagedJointTransfers::EndCall(uint64_t call)
{
    std::erase_if(m_impl->records, [call](const auto& row) { return row.second.call == call; });
}
void ManagedJointTransfers::CancelOwner(uint64_t owner)
{
    std::erase_if(m_impl->records, [owner](const auto& row) { return row.second.owner == owner; });
}
void ManagedJointTransfers::RetireGeneration(uint64_t generation)
{
    std::erase_if(m_impl->records, [generation](const auto& row) { return row.second.generation == generation; });
}
} // namespace fbzz::scene::managed_detail
