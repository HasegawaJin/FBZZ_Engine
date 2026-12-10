/// @file    ManagedRenderTransfers.cpp
/// @brief   finite geometry・連続 page・triangle topology と exact birth の全件検証と原子的 commit。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedRenderTransfers.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ControlPoints/ControlPointResolver.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp>
#include <algorithm>
#include <bit>
#include <Engine/Util/Text/NumberParsing.hpp>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::scene::managed_detail {
namespace {
bool Offset(std::string_view text, uint64_t& value)
{
    return util::ParseInteger(text, value);
}
/// @brief 一括転送の段階。
enum class TransferStep : uint8_t {
    NONE,               ///< 転送の selector ではない。
    BEGIN,              ///< 転送の開始。
    APPEND_PAGE,        ///< 点または頂点のページの追記。
    APPEND_INDEX_PAGE,  ///< 手続き Mesh の添字ページの追記。
    COMMIT,             ///< 確定。
    ABORT               ///< 中止。
};

/// @brief 要求の selector が、一括転送のどの段階かを返す。
/// @param[in] request 受け取った要求。
/// @return 段階。Line と手続き Mesh のどちらの転送でもなければ NONE。
TransferStep ClassifyStep(const ManagedBridgeRequest& request)
{
    if (request.op == ManagedBridgeOp::SERVICE_LINE) {
        switch (static_cast<LineRendererSelector>(request.index)) {
        case LineRendererSelector::BEGIN_POSITION_TRANSFER:
            return TransferStep::BEGIN;
        case LineRendererSelector::APPEND_POSITION_PAGE:
            return TransferStep::APPEND_PAGE;
        case LineRendererSelector::COMMIT_POSITION_TRANSFER:
            return TransferStep::COMMIT;
        case LineRendererSelector::ABORT_POSITION_TRANSFER:
            return TransferStep::ABORT;
        default:
            return TransferStep::NONE;
        }
    }
    if (request.op == ManagedBridgeOp::SERVICE_MESH) {
        switch (static_cast<MeshRendererSelector>(request.index)) {
        case MeshRendererSelector::BEGIN_MESH_TRANSFER:
            return TransferStep::BEGIN;
        case MeshRendererSelector::APPEND_VERTEX_PAGE:
            return TransferStep::APPEND_PAGE;
        case MeshRendererSelector::APPEND_INDEX_PAGE:
            return TransferStep::APPEND_INDEX_PAGE;
        case MeshRendererSelector::COMMIT_MESH_TRANSFER:
            return TransferStep::COMMIT;
        case MeshRendererSelector::ABORT_MESH_TRANSFER:
            return TransferStep::ABORT;
        default:
            return TransferStep::NONE;
        }
    }
    return TransferStep::NONE;
}
uint32_t Kind(ManagedBridgeOp operation)
{
    return static_cast<uint32_t>(operation == ManagedBridgeOp::SERVICE_LINE
        ? ManagedNativeComponentKind::LINE_RENDERER : ManagedNativeComponentKind::MESH_RENDERER);
}
uint64_t Birth(Scene& scene, GameObject& target, ManagedBridgeOp operation)
{
    return operation == ManagedBridgeOp::SERVICE_LINE ? scene.GetComponentLifetime<LineRendererComponent>(target.GetID())
        : scene.GetComponentLifetime<MeshRenderer>(target.GetID());
}
} // namespace

struct ManagedRenderTransfers::Impl {
    struct Record {
        ManagedBridgeOp operation;
        uint64_t owner, instance, generation, call, scene, object, birth, proceduralBirth;
        EntityID entity;
        uint32_t expectedVertices, expectedIndices;
        bool world, verticesOnly;
        std::vector<math::Vector3> points;
        std::vector<MeshVertex> vertices;
        std::vector<uint32_t> indices;
    };
    using Records = std::unordered_map<uint64_t, Record>;
    uint64_t next = 1;
    Records records;

    /// @brief 転送の開始。引数と上限を検査し、記録を作ってトークンを返す。
    ManagedBridgeStatus Begin(const ManagedServiceCall& call, uint64_t birth, ManagedServiceResult& result);
    /// @brief 開始以外の段階を、記録を探して検証したうえで該当の処理へ振り分ける。
    ManagedBridgeStatus Continue(const ManagedServiceCall& call, TransferStep step, uint64_t birth, ManagedServiceResult& result);
    /// @brief 開始以外の段階が指す記録を探し、呼び出し元・操作・Component の寿命の一致を確かめる。
    ManagedBridgeStatus FindRecord(const ManagedServiceCall& call, uint64_t birth, Records::iterator& found);
    /// @brief 記録を破棄して INVALID_ARGUMENT を返す。
    ManagedBridgeStatus Invalid(Records::iterator found);
    /// @brief 点列・頂点列のページを記録へ追加する。
    ManagedBridgeStatus AppendPage(Records::iterator found, const ManagedServiceCall& call, ManagedServiceResult& result);
    /// @brief 手続き Mesh の添字ページを記録へ追加する。
    ManagedBridgeStatus AppendIndexPage(Records::iterator found, const ManagedServiceCall& call, ManagedServiceResult& result);
    /// @brief 集めたデータを Component へ反映し、記録を破棄する。
    ManagedBridgeStatus Commit(Records::iterator found, const ManagedServiceCall& call, ManagedServiceResult& result);
    /// @brief 線の点列を LineRendererComponent へ反映する。
    bool CommitLine(Record& record, GameObject& target);
    /// @brief 頂点・添字を手続き Mesh へ反映する。
    bool CommitMesh(Record& record, Scene& scene, GameObject& target);
};
ManagedRenderTransfers::ManagedRenderTransfers() : m_impl(std::make_unique<Impl>()) {}
ManagedRenderTransfers::~ManagedRenderTransfers() = default;

bool ManagedRenderTransfers::Handles(const ManagedBridgeRequest& request)
{
    return ClassifyStep(request) != TransferStep::NONE;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::Invalid(Records::iterator found)
{
    records.erase(found);
    return ManagedBridgeStatus::INVALID_ARGUMENT;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::Begin(const ManagedServiceCall& call, uint64_t birth, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = call.request;
    const auto& values = call.values;
    // 引数を検査し、保留中の記録の上限を確かめる。
    if (values.size() != 1 || (values[0] != 0 && values[0] != 1) || !call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (records.size() >= 32 || next > static_cast<uint64_t>(INT64_MAX)) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    // 頂点数と添字数を、線なら整数から、メッシュなら 64 ビットの組から読む。
    const bool line = request.op == ManagedBridgeOp::SERVICE_LINE;
    uint32_t vertices = 0, indices = 0;
    if (line) {
        if (call.integer < 0 || static_cast<uint64_t>(call.integer) > MAX_CONTROL_POINT_BINDINGS) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        vertices = static_cast<uint32_t>(call.integer);
    } else {
        const uint64_t counts = std::bit_cast<uint64_t>(call.integer);
        vertices = static_cast<uint32_t>(counts);
        indices = static_cast<uint32_t>(counts >> 32);
        if (indices % 3 || (values[0] == 1 && indices != 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    // 頂点だけの更新なら、既存のメッシュの頂点数が合うことを確かめる。
    const bool verticesOnly = !line && values[0] == 1;
    const auto* procedural = call.target.GetComponent<ProceduralMeshComponent>();
    if (verticesOnly && (!procedural || procedural->builder.VertexCount() != vertices)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 記録を作り、線かメッシュかに応じて必要な領域を確保する。
    Record record{request.op, request.ownerId, request.instanceId, request.generation, request.callId,
        call.scene.GetRenderSceneGeneration(), std::bit_cast<uint64_t>(request.integer), birth,
        verticesOnly ? call.scene.GetComponentLifetime<ProceduralMeshComponent>(call.target.GetID()) : 0,
        call.target.GetID(), vertices, indices, line && values[0] == 1, verticesOnly, {}, {}, {}};
    if (line) {
        if (vertices > record.points.max_size()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        record.points.reserve(vertices);
    } else {
        if (vertices > record.vertices.max_size() || indices > record.indices.max_size()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        record.vertices.reserve(vertices);
        record.indices.reserve(indices);
    }
    // トークンを割り当てて記録を保存し、呼び出し元へ返す。
    const uint64_t token = next++;
    records.emplace(token, std::move(record));
    result = {};
    result.integer = static_cast<int64_t>(token);
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::FindRecord(const ManagedServiceCall& call, uint64_t birth, Records::iterator& found)
{
    const ManagedBridgeRequest& request = call.request;
    if (call.integer <= 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    found = records.find(static_cast<uint64_t>(call.integer));
    if (found == records.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const Record& record = found->second;
    if (record.operation != request.op || record.owner != request.ownerId || record.instance != request.instanceId
        || record.generation != request.generation || record.call != request.callId || record.scene != call.scene.GetRenderSceneGeneration()
        || record.entity != call.target.GetID() || record.object != std::bit_cast<uint64_t>(request.integer)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (record.birth != birth) {
        records.erase(found);
        return ManagedBridgeStatus::NOT_FOUND;
    }
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::AppendPage(Records::iterator found, const ManagedServiceCall& call,
    ManagedServiceResult& result)
{
    Record& record = found->second;
    const auto& values = call.values;
    const auto& text = call.text;
    const bool line = call.request.op == ManagedBridgeOp::SERVICE_LINE;
    uint64_t offset = 0;
    const size_t stride = line ? 3U : 15U;
    const size_t limit = line ? 126U : MANAGED_MESH_VERTEX_PAGE_FLOAT_CAPACITY;
    const size_t written = line ? record.points.size() : record.vertices.size();
    if (text.size() != 1 || !Offset(text[0], offset) || offset != written || values.empty() || values.size() > limit
        || values.size() % stride || offset > record.expectedVertices || values.size() / stride > record.expectedVertices - offset
        || std::any_of(values.begin(), values.end(), [](float value) { return !std::isfinite(value); })) {
        return Invalid(found);
    }
    for (size_t index = 0; index < values.size(); index += stride) {
        if (line) {
            record.points.push_back({values[index], values[index + 1], values[index + 2]});
            continue;
        }
        MeshVertex vertex;
        vertex.position = {values[index], values[index + 1], values[index + 2]};
        vertex.normal = {values[index + 3], values[index + 4], values[index + 5]};
        vertex.tangent = {values[index + 6], values[index + 7], values[index + 8]};
        vertex.uv = {values[index + 9], values[index + 10]};
        vertex.color = {values[index + 11], values[index + 12], values[index + 13], values[index + 14]};
        record.vertices.push_back(vertex);
    }
    result = {};
    result.integer = static_cast<int64_t>(line ? record.points.size() : record.vertices.size());
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::AppendIndexPage(Records::iterator found, const ManagedServiceCall& call,
    ManagedServiceResult& result)
{
    Record& record = found->second;
    const auto& text = call.text;
    uint64_t offset = 0;
    if (record.verticesOnly || !call.values.empty() || text.size() < 2 || text.size() > 128 || !Offset(text[0], offset)
        || offset != record.indices.size() || offset > record.expectedIndices || text.size() - 1 > record.expectedIndices - offset) {
        return Invalid(found);
    }
    std::vector<uint32_t> page;
    page.reserve(text.size() - 1);
    for (size_t index = 1; index < text.size(); ++index) {
        uint64_t value = 0;
        if (!Offset(text[index], value) || value >= record.expectedVertices || value > UINT32_MAX) {
            return Invalid(found);
        }
        page.push_back(static_cast<uint32_t>(value));
    }
    record.indices.insert(record.indices.end(), page.begin(), page.end());
    result = {};
    result.integer = static_cast<int64_t>(record.indices.size());
    return ManagedBridgeStatus::OK;
}

bool ManagedRenderTransfers::Impl::CommitLine(Record& record, GameObject& target)
{
    if (record.points.size() != record.expectedVertices) {
        return false;
    }
    auto* component = target.GetComponent<LineRendererComponent>();
    component->points = std::move(record.points);
    component->space = record.world ? LineSpace::World : LineSpace::Local;
    component->pointSourceMode = ControlPointSourceMode::INLINE;
    component->pointRuntimeMode = ControlPointRuntimeMode::LIVE;
    return true;
}

bool ManagedRenderTransfers::Impl::CommitMesh(Record& record, Scene& scene, GameObject& target)
{
    if (record.vertices.size() != record.expectedVertices || record.indices.size() != record.expectedIndices) {
        return false;
    }
    auto* procedural = target.GetComponent<ProceduralMeshComponent>();
    if (!record.verticesOnly) {
        if (!procedural) {
            procedural = &target.AddComponent<ProceduralMeshComponent>();
        }
        procedural->builder.Vertices() = std::move(record.vertices);
        procedural->builder.Indices() = std::move(record.indices);
        procedural->dirty = MeshDirty::All;
        procedural->enabled = true;
        auto* renderer = target.GetComponent<MeshRenderer>();
        renderer->meshPath.clear();
        renderer->meshPathDirty = false;
        renderer->enabled = true;
        return true;
    }
    if (!procedural || scene.GetComponentLifetime<ProceduralMeshComponent>(target.GetID()) != record.proceduralBirth
        || procedural->builder.VertexCount() != record.expectedVertices) {
        return false;
    }
    // 頂点だけの更新でも既存 topology 全件を照合し、変更済みの不正な添字を GPU へ渡さない。
    const auto& topology = procedural->builder.Indices();
    if (topology.size() % 3 || std::any_of(topology.begin(), topology.end(), [&record](uint32_t index) { return index >= record.expectedVertices; })) {
        return false;
    }
    procedural->builder.Vertices() = std::move(record.vertices);
    if (procedural->dirty != MeshDirty::All) {
        procedural->dirty = MeshDirty::Vertices;
    }
    return true;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::Commit(Records::iterator found, const ManagedServiceCall& call,
    ManagedServiceResult& result)
{
    if (!call.values.empty() || !call.text.empty()) {
        return Invalid(found);
    }
    Record& record = found->second;
    const bool committed = call.request.op == ManagedBridgeOp::SERVICE_LINE
        ? CommitLine(record, call.target) : CommitMesh(record, call.scene, call.target);
    if (!committed) {
        return Invalid(found);
    }
    records.erase(found);
    result = {};
    result.integer = 1;
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::Continue(const ManagedServiceCall& call, TransferStep step, uint64_t birth,
    ManagedServiceResult& result)
{
    Records::iterator found;
    const ManagedBridgeStatus status = FindRecord(call, birth, found);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    switch (step) {
    // ABORT: 記録を破棄する。
    case TransferStep::ABORT:
        if (!call.values.empty() || !call.text.empty()) {
            return Invalid(found);
        }
        records.erase(found);
        result = {};
        return ManagedBridgeStatus::OK;
    case TransferStep::APPEND_PAGE:
        return AppendPage(found, call, result);
    case TransferStep::APPEND_INDEX_PAGE:
        return AppendIndexPage(found, call, result);
    default:
        return Commit(found, call, result);
    }
}

ManagedBridgeStatus ManagedRenderTransfers::Run(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = call.request;
    // 転送の段階 (開始・ページ追加・コミットなど) を判別し、呼び出し元の識別子を検査する。
    const TransferStep step = ClassifyStep(request);
    if (step == TransferStep::NONE) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!request.callId || !request.ownerId || !request.instanceId || !request.generation
        || call.target.GetScene() != &call.scene || call.scene.GetGameObject(call.target.GetID()) != &call.target) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 転送は全て WRITE。読み取りかどうかは契約の属性表から引く。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || info->access != ManagedSelectorAccess::WRITE || request.flags) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 転送の対象を決め、対象の Component の寿命を確かめる。
    const uint64_t birth = Birth(call.scene, call.target, request.op);
    if (!birth || ManagedObjectControls::IsPendingComponentRemoval(call.target, Kind(request.op))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (step == TransferStep::BEGIN) {
        return m_impl->Begin(call, birth, result);
    }
    return m_impl->Continue(call, step, birth, result);
}
void ManagedRenderTransfers::CancelOwner(uint64_t owner)
{
    std::erase_if(m_impl->records, [owner](const auto& entry) { return entry.second.owner == owner; });
}
void ManagedRenderTransfers::RetireGeneration(uint64_t generation)
{
    std::erase_if(m_impl->records, [generation](const auto& entry) { return entry.second.generation == generation; });
}
void ManagedRenderTransfers::EndCall(uint64_t call)
{
    std::erase_if(m_impl->records, [call](const auto& entry) { return entry.second.call == call; });
}
} // namespace fbzz::scene::managed_detail
