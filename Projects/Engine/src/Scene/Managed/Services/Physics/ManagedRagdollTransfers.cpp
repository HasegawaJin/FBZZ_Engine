/// @file    ManagedRagdollTransfers.cpp
/// @brief   UTF8 と recipe revision を検証し全骨名の受信後だけ実 row に移す。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedRagdollTransfers.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../../Interop/ManagedUtf8.hpp"
#include <Engine/Util/Text/NumberParsing.hpp>
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <string_view>
#include <unordered_map>
#include <vector>
namespace fbzz::scene::managed_detail {
namespace {

/// @note 骨名の各チャンクは U+0000 を含まず、符号位置の境界で終わること。
bool IsBoneNameChunk(std::string_view text)
{
    ManagedUtf8Validator validator;
    return text.find('\0') == std::string_view::npos && validator.Push(text) && validator.IsComplete();
}
/// @brief 転送中の Ragdoll の根の骨の recipe 1 件。
struct RagdollRecord {
    uint64_t owner, generation, instance, call, scene, birth, expected;
    EntityID entity;
    bool exclusions;
    int depth, previousDepth;
    std::string previousRoot, pendingName;
    std::vector<std::string> previousNames, names;
};
/// @brief 転送の記録の表。
struct RagdollState {
    uint64_t next = 1;                                  ///< 次に発行する転送のトークン。
    std::unordered_map<uint64_t, RagdollRecord> records; ///< トークンから記録への表。
};
/// @brief 転送を始める。記録を作り、トークンを result.integer へ書く。
ManagedBridgeStatus BeginRootTransfer(RagdollState& state, const ManagedServiceCall& call, RagdollComponent& row, ManagedServiceResult& result)
{
    const auto& request = call.request;
    const auto& values = call.values;
    const auto& text = call.text;
    uint64_t count = 0;
    if (call.integer < 0 || call.integer > INT32_MAX || values.size() != 1 || (values[0] != 0 && values[0] != 1) || text.size() != 1 || !util::ParseInteger(text[0], count)
        || count > std::vector<std::string>{}.max_size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (state.records.size() >= 32 || state.next > INT64_MAX) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    const bool exclusions = values[0] != 0;
    const EntityID entity = call.target.GetID();
    RagdollRecord record{request.ownerId, request.generation, request.instanceId, request.callId, call.scene.GetRenderSceneGeneration(),
        call.scene.GetComponentLifetime<RagdollComponent>(entity), count, entity, exclusions, static_cast<int>(call.integer), row.maxDepth,
        row.rootBoneName, {}, exclusions ? row.excludedRootBones : row.extraRootBones, {}};
    record.names.reserve(static_cast<size_t>(count));
    const uint64_t token = state.next++;
    state.records.emplace(token, std::move(record));
    result = {};
    result.integer = static_cast<int64_t>(token);
    return ManagedBridgeStatus::OK;
}
/// @brief 根の骨の名前をチャンク単位で追加する。完成した名前の数を result.integer へ書く。
ManagedBridgeStatus AppendRootNameChunk(RagdollRecord& record, const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const auto& values = call.values;
    const auto& text = call.text;
    uint64_t index = 0, offset = 0;
    if (values.size() != 1 || (values[0] != 0 && values[0] != 1) || text.size() != 3 || !util::ParseInteger(text[0], index) || !util::ParseInteger(text[1], offset)
        || index != record.names.size() || index >= record.expected || offset != record.pendingName.size() || text[2].empty()
        || text[2].size() > 32768 || !IsBoneNameChunk(text[2]) || text[2].size() > record.pendingName.max_size() - record.pendingName.size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    record.pendingName.append(text[2]);
    if (values[0] != 0) {
        record.names.push_back(std::move(record.pendingName));
        record.pendingName.clear();
    }
    result = {};
    result.integer = static_cast<int64_t>(record.names.size());
    return ManagedBridgeStatus::OK;
}
/// @brief 集めた名前を、除外または追加の根の骨として Component へ反映する。
void ApplyRootRecipe(RagdollRecord& record, RagdollComponent& row)
{
    if (record.exclusions) {
        row.excludedRootBones = std::move(record.names);
        return;
    }
    std::string root;
    std::vector<std::string> extra;
    if (!record.names.empty()) {
        root = std::move(record.names.front());
        extra.reserve(record.names.size() - 1);
        for (size_t index = 1; index < record.names.size(); ++index) {
            extra.push_back(std::move(record.names[index]));
        }
    }
    // 全 allocation を済ませてから recipe だけを移し、稼働中 rig の所有状態は複製しない。
    row.rootBoneName = std::move(root);
    row.extraRootBones = std::move(extra);
    row.maxDepth = record.depth;
}
/// @brief 記録の存在中に Component の寿命と recipe が変わっていないかを返す。
bool RecordStillValid(const RagdollRecord& record, const ManagedServiceCall& call, const RagdollComponent& row)
{
    const bool sameRecipe = record.exclusions ? row.excludedRootBones == record.previousNames
        : row.rootBoneName == record.previousRoot && row.extraRootBones == record.previousNames && row.maxDepth == record.previousDepth;
    return call.scene.GetComponentLifetime<RagdollComponent>(call.target.GetID()) == record.birth && sameRecipe;
}
/// @brief BEGIN 以外の操作。記録を探して呼び出し元と Component の寿命が一致することを確かめてから、中止・追加・確定を行う。
ManagedBridgeStatus RunRecordedTransfer(RagdollState& state, const ManagedServiceCall& call, RagdollComponent& row, ManagedServiceResult& result)
{
    const auto& request = call.request;
    if (call.integer <= 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = state.records.find(static_cast<uint64_t>(call.integer));
    if (found == state.records.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    auto& record = found->second;
    if (record.owner != request.ownerId || record.generation != request.generation || record.instance != request.instanceId || record.call != request.callId
        || record.scene != call.scene.GetRenderSceneGeneration() || record.entity != call.target.GetID()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (!RecordStillValid(record, call, row)) {
        state.records.erase(found);
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const auto selector = static_cast<RagdollSelector>(request.index);
    ManagedBridgeStatus status = ManagedBridgeStatus::INVALID_ARGUMENT;
    if (selector == RagdollSelector::APPEND_ROOT_NAME_CHUNK) {
        status = AppendRootNameChunk(record, call, result);
        if (status == ManagedBridgeStatus::OK) {
            return status;
        }
    } else if (call.values.empty() && call.text.empty()) {
        // ABORT_ROOT_TRANSFER は記録の破棄、COMMIT_ROOT_TRANSFER は名前が揃っているときだけ反映する。
        const bool abort = selector == RagdollSelector::ABORT_ROOT_TRANSFER;
        const bool commit = selector == RagdollSelector::COMMIT_ROOT_TRANSFER && record.names.size() == record.expected && record.pendingName.empty();
        if (commit) {
            ApplyRootRecipe(record, row);
        }
        if (abort || commit) {
            state.records.erase(found);
            result = {};
            return ManagedBridgeStatus::OK;
        }
    }
    state.records.erase(found);
    return status;
}
} // namespace
struct ManagedRagdollTransfers::Impl : RagdollState { };
ManagedRagdollTransfers::ManagedRagdollTransfers() : m_impl(std::make_unique<Impl>()) {}
ManagedRagdollTransfers::~ManagedRagdollTransfers() = default;
bool ManagedRagdollTransfers::Handles(const ManagedBridgeRequest& request)
{
    if (request.op != ManagedBridgeOp::SERVICE_RAGDOLL) {
        return false;
    }
    switch (static_cast<RagdollSelector>(request.index)) {
    case RagdollSelector::BEGIN_ROOT_TRANSFER:
    case RagdollSelector::APPEND_ROOT_NAME_CHUNK:
    case RagdollSelector::COMMIT_ROOT_TRANSFER:
    case RagdollSelector::ABORT_ROOT_TRANSFER:
        return true;
    default:
        return false;
    }
}
/// @brief Ragdoll の根の骨の転送の selector を、実行条件と対象を検査してから処理する。
ManagedBridgeStatus ManagedRagdollTransfers::Run(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const auto& request = call.request;
    // この要求が Ragdoll の転送用 selector かを確かめる。
    if (!Handles(request)) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    // 実行条件 (Play 中の固定更新だけ) と WRITE であることは、契約の属性表から引く。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || info->access != ManagedSelectorAccess::WRITE || !IsManagedSelectorScopeAllowed(info->scope, call.fixedUpdate)
        || request.flags || !request.ownerId || !request.instanceId || !request.generation || !request.callId) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    auto* row = call.target.GetComponent<RagdollComponent>();
    if (!row || ManagedObjectControls::IsPendingComponentRemoval(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::RAGDOLL))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (static_cast<RagdollSelector>(request.index) == RagdollSelector::BEGIN_ROOT_TRANSFER) {
        return BeginRootTransfer(*m_impl, call, *row, result);
    }
    return RunRecordedTransfer(*m_impl, call, *row, result);
}
void ManagedRagdollTransfers::EndCall(uint64_t call)
{
    std::erase_if(m_impl->records, [call](const auto& item) { return item.second.call == call; });
}
void ManagedRagdollTransfers::CancelOwner(uint64_t owner)
{
    std::erase_if(m_impl->records, [owner](const auto& item) { return item.second.owner == owner; });
}
void ManagedRagdollTransfers::RetireGeneration(uint64_t generation)
{
    std::erase_if(m_impl->records, [generation](const auto& item) { return item.second.generation == generation; });
}
} // namespace fbzz::scene::managed_detail
