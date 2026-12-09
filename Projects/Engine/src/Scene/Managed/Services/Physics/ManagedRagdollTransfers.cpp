/// @file    ManagedRagdollTransfers.cpp
/// @brief   UTF8 と recipe revision を検証し全骨名の受信後だけ実 row に移す。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedRagdollTransfers.hpp"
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
} // namespace
struct ManagedRagdollTransfers::Impl {
    struct Record {
        uint64_t owner, generation, instance, call, scene, birth, expected;
        EntityID entity;
        bool exclusions;
        int depth, previousDepth;
        std::string previousRoot, pendingName;
        std::vector<std::string> previousNames, names;
    };
    uint64_t next = 1;
    std::unordered_map<uint64_t, Record> records;
};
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
ManagedBridgeStatus ManagedRagdollTransfers::Run(Scene& scene, GameObject& target, const ManagedBridgeRequest& request,
    int64_t integer, std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result, bool fixedUpdate)
{
    // この要求が Ragdoll の転送用 selector かを確かめる。
    if (!Handles(request)) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const auto selector = static_cast<RagdollSelector>(request.index);

    // 実行条件 (Play 中の固定更新だけ) と WRITE であることは、契約の属性表から引く。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || info->access != ManagedSelectorAccess::WRITE || !IsManagedSelectorScopeAllowed(info->scope, fixedUpdate)
        || request.flags || !request.ownerId || !request.instanceId || !request.generation || !request.callId) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    auto* row = target.GetComponent<RagdollComponent>();
    if (!row || ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(ManagedNativeComponentKind::RAGDOLL))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // BEGIN_ROOT_TRANSFER: 転送の記録を作る。
    if (selector == RagdollSelector::BEGIN_ROOT_TRANSFER) {
        uint64_t count = 0;
        if (integer < 0 || integer > INT32_MAX || values.size() != 1 || (values[0] != 0 && values[0] != 1) || text.size() != 1 || !util::ParseInteger(text[0], count)
            || count > std::vector<std::string>{}.max_size()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (m_impl->records.size() >= 32 || m_impl->next > INT64_MAX) {
            return ManagedBridgeStatus::PENDING_LIMIT;
        }
        const bool exclusions = values[0] != 0;
        Impl::Record record{request.ownerId, request.generation, request.instanceId, request.callId, scene.GetRenderSceneGeneration(),
            scene.GetComponentLifetime<RagdollComponent>(target.GetID()), count, target.GetID(), exclusions, static_cast<int>(integer), row->maxDepth,
            row->rootBoneName, {}, exclusions ? row->excludedRootBones : row->extraRootBones, {}};
        record.names.reserve(static_cast<size_t>(count));
        const uint64_t token = m_impl->next++;
        m_impl->records.emplace(token, std::move(record));
        result = {};
        result.integer = static_cast<int64_t>(token);
        return ManagedBridgeStatus::OK;
    }
    // BEGIN 以外は、記録を探して呼び出し元と Component の寿命が一致することを確かめる。
    if (integer <= 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = m_impl->records.find(static_cast<uint64_t>(integer));
    if (found == m_impl->records.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    auto& record = found->second;
    if (record.owner != request.ownerId || record.generation != request.generation || record.instance != request.instanceId || record.call != request.callId
        || record.scene != scene.GetRenderSceneGeneration() || record.entity != target.GetID()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const bool sameRecipe = record.exclusions ? row->excludedRootBones == record.previousNames
        : row->rootBoneName == record.previousRoot && row->extraRootBones == record.previousNames && row->maxDepth == record.previousDepth;
    if (scene.GetComponentLifetime<RagdollComponent>(target.GetID()) != record.birth || !sameRecipe) {
        m_impl->records.erase(found);
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const auto invalid = [&]() { m_impl->records.erase(found); return ManagedBridgeStatus::INVALID_ARGUMENT; };
    // ABORT_ROOT_TRANSFER: 記録を破棄する。
    if (selector == RagdollSelector::ABORT_ROOT_TRANSFER) {
        if (!values.empty() || !text.empty()) {
            return invalid();
        }
        m_impl->records.erase(found);
        result = {};
        return ManagedBridgeStatus::OK;
    }
    // APPEND_ROOT_NAME_CHUNK: 根の骨の名前をチャンク単位で追加する。
    if (selector == RagdollSelector::APPEND_ROOT_NAME_CHUNK) {
        uint64_t index = 0, offset = 0;
        if (values.size() != 1 || (values[0] != 0 && values[0] != 1) || text.size() != 3 || !util::ParseInteger(text[0], index) || !util::ParseInteger(text[1], offset)
            || index != record.names.size() || index >= record.expected || offset != record.pendingName.size() || text[2].empty()
            || text[2].size() > 32768 || !IsBoneNameChunk(text[2]) || text[2].size() > record.pendingName.max_size() - record.pendingName.size()) {
            return invalid();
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
    // COMMIT_ROOT_TRANSFER: 集めた名前を、除外または追加の根の骨として Component へ反映する。
    if (selector != RagdollSelector::COMMIT_ROOT_TRANSFER || !values.empty() || !text.empty() || record.names.size() != record.expected || !record.pendingName.empty()) {
        return invalid();
    }
    if (record.exclusions) {
        row->excludedRootBones = std::move(record.names);
    }
    else {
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
        row->rootBoneName = std::move(root);
        row->extraRootBones = std::move(extra);
        row->maxDepth = record.depth;
    }
    m_impl->records.erase(found);
    result = {};
    return ManagedBridgeStatus::OK;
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
