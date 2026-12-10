/// @file    ManagedBatchTransfers.cpp
/// @brief   bounded packet から全件候補を組み立て、全体 preflight 後だけ変更する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedBatchTransfers.hpp"
#include "ManagedObjectLifecycle.hpp"
#include <Engine/Scene/Scene.hpp>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
namespace fbzz::scene::managed_detail {
namespace {
/// 1 回の一括操作が開始から公開まで保持する記録。入力は ページ単位で集め、出力は準備時に用意する。
struct BatchRecord {
    ManagedBridgeRequest original;
    uint64_t scene = 0;
    uint32_t stride = 0, outputStride = 0, received = 0;
    bool prepared = false;
    bool published = false;
    uint32_t applied = 0, skipped = 0;
    std::string input, output;
};

/// 1 回だけ実行した query の全結果。page 転送で読み出し終えるまで保持する。
struct BatchQuery {
    ManagedBridgeRequest original;
    uint64_t scene;
    uint32_t count;
    std::string bytes;
};

/// 記録と query の保管庫。同時に保持できる件数は両方の合計で上限がある。
struct BatchState {
    std::unordered_map<uint64_t, BatchRecord> records;
    std::unordered_map<uint64_t, BatchQuery> queries;
    uint64_t next = 1;
};

/// phase 3 (準備) と phase 6 (公開) の処理が共有する実行文脈。
struct BatchCall {
    Scene& scene;
    ManagedTransformBatch& transforms;
    ManagedTransformBatch::ObjectResolver resolver;
    void* context;
    ManagedBridgeReply& reply;
    bool publish;
};

/// 操作とオプションを確認し、呼び出し元を照合できる要求かを確かめる。
ManagedBridgeStatus CheckBatchRequest(const ManagedBridgeRequest& request, bool hasResolver, uint32_t options)
{
    const bool read = request.op == ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS;
    const bool set = request.op == ManagedBridgeOp::OBJECTS_SET_WORLD_POSITIONS;
    const bool translate = request.op == ManagedBridgeOp::OBJECTS_TRANSLATE_WORLD;
    const bool destroy = request.op == ManagedBridgeOp::OBJECTS_DESTROY;
    if (!read && !set && !translate && !destroy) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (translate ? options > 1 : options != 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!hasResolver || !request.ownerId || !request.instanceId || !request.generation || !request.callId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

/// 開始要求の中身を検証する。転送する行は含めず、操作に応じて遅延時間または移動量を確かめる。
ManagedBridgeStatus CheckBatchBegin(const ManagedBridgeRequest& request)
{
    if (request.integer || request.inputBytes || request.outputCapacity || request.reserved0 || request.reserved1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (request.op == ManagedBridgeOp::OBJECTS_DESTROY && (!std::isfinite(request.x) || request.x < 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (request.op == ManagedBridgeOp::OBJECTS_TRANSLATE_WORLD
        && (!std::isfinite(request.x) || !std::isfinite(request.y) || !std::isfinite(request.z))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

/// phase 1: 転送の記録を作って開始する。応答にトークンと Scene の世代を返す。
ManagedBridgeStatus BeginBatch(BatchState& state, Scene& scene, const ManagedBridgeRequest& request, uint32_t options,
    ManagedBridgeReply& reply)
{
    const ManagedBridgeStatus beginStatus = CheckBatchBegin(request);
    if (beginStatus != ManagedBridgeStatus::OK) {
        return beginStatus;
    }
    if (state.records.size() + state.queries.size() >= 32 || state.next > static_cast<uint64_t>(INT64_MAX)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const bool read = request.op == ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS;
    const bool set = request.op == ManagedBridgeOp::OBJECTS_SET_WORLD_POSITIONS;
    BatchRecord record;
    record.original = request;
    record.original.flags = options;
    record.scene = scene.GetRenderSceneGeneration();
    record.stride = set ? kManagedBatchSetItemBytes : kManagedBatchReferenceBytes;
    record.outputStride = read ? kManagedBatchReadItemBytes : set ? kManagedBatchStatusBytes : 0;
    const uint64_t bytes = static_cast<uint64_t>(request.index) * record.stride;
    if (bytes > record.input.max_size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    record.input.reserve(static_cast<size_t>(bytes));
    const uint64_t token = state.next++;
    state.records.emplace(token, std::move(record));
    reply.integer = static_cast<int64_t>(token);
    reply.callId = scene.GetRenderSceneGeneration();
    return ManagedBridgeStatus::OK;
}

/// phase 2 以降: 記録を探し、呼び出し元と Scene の世代が一致することを確かめる。
ManagedBridgeStatus LookupBatchRecord(BatchState& state, Scene& scene, const ManagedBridgeRequest& request, uint32_t options,
    BatchRecord*& record)
{
    if (request.integer <= 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = state.records.find(static_cast<uint64_t>(request.integer));
    if (found == state.records.end()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const auto& original = found->second.original;
    if (original.op != request.op || original.ownerId != request.ownerId || original.instanceId != request.instanceId
        || original.generation != request.generation || original.callId != request.callId || original.flags != options
        || found->second.scene != scene.GetRenderSceneGeneration()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    record = &found->second;
    return ManagedBridgeStatus::OK;
}

/// phase 5: 記録を破棄して終了する。
ManagedBridgeStatus CloseBatch(BatchState& state, const ManagedBridgeRequest& request)
{
    if (request.index || request.inputBytes || request.outputCapacity) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    state.records.erase(static_cast<uint64_t>(request.integer));
    return ManagedBridgeStatus::OK;
}

/// phase 2: 入力のページを記録へ追加する。ページの形が不正なら記録ごと破棄する。
ManagedBridgeStatus StageBatchInput(BatchState& state, BatchRecord& record, const ManagedBridgeRequest& request,
    ManagedBridgeReply& reply)
{
    const auto& original = record.original;
    if (record.prepared || request.outputCapacity || request.inputBytes == 0 || request.inputBytes > kManagedBatchPacketMaxBytes
        || request.inputBytes % record.stride || request.index != record.received
        || request.inputBytes / record.stride > original.index - record.received || !request.input) {
        state.records.erase(static_cast<uint64_t>(request.integer));
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    record.input.append(request.input, request.inputBytes);
    record.received += request.inputBytes / record.stride;
    reply.integer = record.received;
    return ManagedBridgeStatus::OK;
}

/// 一括破棄の入力の行から対象の参照を取り出して解決する。シーンの世代が違う行は SCENE_MISMATCH。
ManagedBridgeStatus ResolveDestroyTargets(const BatchCall& call, const BatchRecord& record, std::vector<GameObject*>& targets)
{
    targets.reserve(record.original.index);
    for (uint32_t index = 0; index < record.original.index; ++index) {
        uint64_t token = 0, lifetime = 0;
        const char* row = record.input.data() + static_cast<size_t>(index) * record.stride;
        std::memcpy(&token, row, 8);
        std::memcpy(&lifetime, row + 8, 8);
        if ((token && !lifetime) || (lifetime && lifetime != record.scene)) {
            return ManagedBridgeStatus::SCENE_MISMATCH;
        }
        GameObject* target = nullptr;
        if (token) {
            const ManagedBridgeStatus status = call.resolver(call.context, token, target);
            if (status != ManagedBridgeStatus::OK) {
                return status;
            }
        }
        targets.push_back(target);
    }
    return ManagedBridgeStatus::OK;
}

/// 一括破棄。まず検査用に破棄を試し、公開フェーズなら準備時と同じ結果になることを確かめてから実際に破棄する。
ManagedBridgeStatus RunDestroyBatch(const BatchCall& call, const BatchRecord& record)
{
    std::vector<GameObject*> targets;
    const ManagedBridgeStatus resolveStatus = ResolveDestroyTargets(call, record, targets);
    if (resolveStatus != ManagedBridgeStatus::OK) {
        return resolveStatus;
    }
    const auto& original = record.original;
    auto& reply = call.reply;
    const ManagedBridgeStatus trialStatus = ManagedObjectLifecycle::DestroyMany(call.scene, targets, original.x, reply.index, reply.flags, false);
    if (trialStatus != ManagedBridgeStatus::OK || !call.publish) {
        return trialStatus;
    }
    if (reply.index != record.applied || reply.flags != record.skipped) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    return ManagedObjectLifecycle::DestroyMany(call.scene, targets, original.x, reply.index, reply.flags, true);
}

/// 座標の一括読み書き。出力の大きさを検査して領域を用意し、公開フェーズの書き込みは準備時と結果が一致することを確かめてから反映する。
ManagedBridgeStatus RunTransformBatch(const BatchCall& call, BatchRecord& record)
{
    const auto& original = record.original;
    const bool read = original.op == ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS;
    const uint64_t bytes = static_cast<uint64_t>(original.index) * record.outputStride;
    if (bytes > record.output.max_size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    std::string freshOutput;
    auto& destination = call.publish ? freshOutput : record.output;
    if (!call.publish || !read) {
        destination.resize(static_cast<size_t>(bytes));
    }
    // 読み取りの公開は準備済みの件数を返し、それ以外は一括処理を実行する。
    auto& reply = call.reply;
    if (call.publish && read) {
        reply.index = record.applied;
        reply.flags = record.skipped;
        return ManagedBridgeStatus::OK;
    }
    const ManagedBridgeStatus trialStatus = call.transforms.RunAggregate({call.scene, call.resolver, call.context}, original, record.input, destination, reply, false);
    if (trialStatus != ManagedBridgeStatus::OK || !call.publish) {
        return trialStatus;
    }
    if (reply.index != record.applied || reply.flags != record.skipped || destination != record.output) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    return call.transforms.RunAggregate({call.scene, call.resolver, call.context}, original, record.input, destination, reply, true);
}

/// phase 3 (準備) と phase 6 (公開)。失敗したら記録を捨て、成功したら結果を記録へ残す。
ManagedBridgeStatus PrepareOrPublishBatch(BatchState& state, const BatchCall& call, BatchRecord& record, const ManagedBridgeRequest& request)
{
    const bool publish = call.publish;
    const auto token = static_cast<uint64_t>(request.integer);
    if ((publish ? !record.prepared || record.published : record.prepared) || record.received != record.original.index
        || request.inputBytes || request.outputCapacity || request.index) {
        state.records.erase(token);
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool destroy = record.original.op == ManagedBridgeOp::OBJECTS_DESTROY;
    const ManagedBridgeStatus status = destroy ? RunDestroyBatch(call, record) : RunTransformBatch(call, record);
    auto& reply = call.reply;
    if (status != ManagedBridgeStatus::OK) {
        reply.index = reply.flags = reply.outputBytes = 0;
        state.records.erase(token);
        return status;
    }
    record.prepared = true;
    record.published = publish;
    record.applied = reply.index;
    record.skipped = reply.flags;
    reply.outputBytes = 0;
    reply.generation = record.output.size();
    return ManagedBridgeStatus::OK;
}

/// phase 4: 用意した結果を、呼び出し側のバッファへオフセットから読み出す。
ManagedBridgeStatus ReadBatchPage(const BatchRecord& record, const ManagedBridgeRequest& request, ManagedBridgeReply& reply)
{
    const uint64_t offset = (static_cast<uint64_t>(request.reserved1) << 32) | request.reserved0;
    if (!record.prepared || record.published || request.inputBytes || !request.output || !request.outputCapacity
        || request.outputCapacity > kManagedBatchPacketMaxBytes || offset > record.output.size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const size_t count = std::min<size_t>(request.outputCapacity, record.output.size() - static_cast<size_t>(offset));
    if (count) {
        std::memcpy(request.output, record.output.data() + static_cast<size_t>(offset), count);
    }
    reply.outputBytes = static_cast<uint32_t>(count);
    reply.generation = record.output.size();
    reply.integer = static_cast<int64_t>(offset + count);
    reply.flags = offset + count == record.output.size() ? 1U : 0U;
    return ManagedBridgeStatus::OK;
}
} // namespace

struct ManagedBatchTransfers::Impl : BatchState {};
ManagedBatchTransfers::ManagedBatchTransfers() : m_impl(std::make_unique<Impl>()) {}
ManagedBatchTransfers::~ManagedBatchTransfers() = default;
ManagedBridgeStatus ManagedBatchTransfers::Run(Scene& scene, const ManagedBridgeRequest& request, ManagedBridgeReply& reply,
    ManagedTransformBatch& transforms, ManagedTransformBatch::ObjectResolver resolver, void* context)
{
    // 要求の段階 (phase) とオプションを取り出し、操作と呼び出し元を確認する。
    reply = {};
    const uint32_t phase = request.flags >> 8, options = request.flags & 255U;
    const ManagedBridgeStatus requestStatus = CheckBatchRequest(request, resolver != nullptr, options);
    if (requestStatus != ManagedBridgeStatus::OK) {
        return requestStatus;
    }
    if (phase == 1) {
        return BeginBatch(*m_impl, scene, request, options, reply);
    }
    // phase 2 以降は、記録を探して呼び出し元が一致することを確かめる。
    BatchRecord* record = nullptr;
    const ManagedBridgeStatus lookupStatus = LookupBatchRecord(*m_impl, scene, request, options, record);
    if (lookupStatus != ManagedBridgeStatus::OK) {
        return lookupStatus;
    }
    reply.callId = record->scene;
    if (phase != 4 && (request.reserved0 || request.reserved1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (phase) {
    case 2:
        return StageBatchInput(*m_impl, *record, request, reply);
    case 3:
    case 6:
        return PrepareOrPublishBatch(*m_impl, BatchCall{scene, transforms, resolver, context, reply, phase == 6}, *record, request);
    case 4:
        return ReadBatchPage(*record, request, reply);
    case 5:
        return CloseBatch(*m_impl, request);
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
}
ManagedBridgeStatus ManagedBatchTransfers::OpenRead(Scene& scene, const ManagedBridgeRequest& request, std::string&& bytes,
    uint32_t count, ManagedBridgeReply& reply)
{
    if (!request.ownerId || !request.instanceId || !request.generation || !request.callId || request.flags > 255U) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (bytes.size() > static_cast<uint64_t>(INT64_MAX)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (m_impl->queries.size() + m_impl->records.size() >= 32 || m_impl->next > static_cast<uint64_t>(INT64_MAX)) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    const uint64_t token = m_impl->next++, total = bytes.size(), lifetime = scene.GetRenderSceneGeneration();
    m_impl->queries.emplace(token, BatchQuery{request, lifetime, count, std::move(bytes)});
    reply.integer = static_cast<int64_t>(token);
    reply.index = count;
    reply.generation = total;
    reply.callId = lifetime;
    reply.outputBytes = total <= UINT32_MAX ? static_cast<uint32_t>(total) : 0;
    return ManagedBridgeStatus::OK;
}
ManagedBridgeStatus ManagedBatchTransfers::ReadSnapshot(Scene& scene, const ManagedBridgeRequest& request, ManagedBridgeReply& reply)
{
    reply = {};
    if (request.integer <= 0 || request.inputBytes) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = m_impl->queries.find(static_cast<uint64_t>(request.integer));
    if (found == m_impl->queries.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto& captured = found->second;
    const auto& original = captured.original;
    if (original.op != request.op || original.ownerId != request.ownerId || original.instanceId != request.instanceId
        || original.generation != request.generation || original.callId != request.callId || (request.flags & 255U) != original.flags
        || captured.scene != scene.GetRenderSceneGeneration()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    reply.callId = captured.scene;
    const uint32_t phase = request.flags >> 8;
    if (phase == 3) {
        if (request.outputCapacity || request.index || request.reserved0 || request.reserved1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        m_impl->queries.erase(found);
        return ManagedBridgeStatus::OK;
    }
    const uint64_t offset = (static_cast<uint64_t>(request.reserved1) << 32) | request.reserved0;
    if (phase != 2 || request.index || !request.output || !request.outputCapacity || request.outputCapacity > kManagedBatchPacketMaxBytes || offset > captured.bytes.size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const size_t count = std::min<size_t>(request.outputCapacity, captured.bytes.size() - static_cast<size_t>(offset));
    if (count) {
        std::memcpy(request.output, captured.bytes.data() + static_cast<size_t>(offset), count);
    }
    reply.outputBytes = static_cast<uint32_t>(count);
    reply.generation = captured.bytes.size();
    reply.index = captured.count;
    reply.integer = static_cast<int64_t>(offset + count);
    reply.flags = offset + count == captured.bytes.size() ? 1U : 0U;
    return ManagedBridgeStatus::OK;
}
void ManagedBatchTransfers::EndCall(uint64_t call) {
    std::erase_if(m_impl->records, [call](const auto& row) { return row.second.original.callId == call; });
    std::erase_if(m_impl->queries, [call](const auto& row) { return row.second.original.callId == call; });
}
void ManagedBatchTransfers::CancelOwner(uint64_t owner) {
    std::erase_if(m_impl->records, [owner](const auto& row) { return row.second.original.ownerId == owner; });
    std::erase_if(m_impl->queries, [owner](const auto& row) { return row.second.original.ownerId == owner; });
}
void ManagedBatchTransfers::RetireGeneration(uint64_t generation) {
    std::erase_if(m_impl->records, [generation](const auto& row) { return row.second.original.generation == generation; });
    std::erase_if(m_impl->queries, [generation](const auto& row) { return row.second.original.generation == generation; });
}
} // namespace fbzz::scene::managed_detail
