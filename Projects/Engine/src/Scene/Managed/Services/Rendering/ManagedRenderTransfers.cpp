/// @file    ManagedRenderTransfers.cpp
/// @brief   finite な点・連続 page と exact birth の全件検証と原子的 commit。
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
#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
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
    NONE,        ///< 転送の selector ではない。
    BEGIN,       ///< 転送の開始。
    APPEND_PAGE, ///< 点のページの追記。
    COMMIT,      ///< 確定。
    ABORT        ///< 中止。
};

/// @brief 要求の selector が、一括転送のどの段階かを返す。
/// @param[in] request 受け取った要求。
/// @return 段階。Line の転送でなければ NONE。
TransferStep ClassifyStep(const ManagedBridgeRequest& request)
{
    if (request.op != ManagedBridgeOp::SERVICE_LINE) {
        return TransferStep::NONE;
    }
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
} // namespace

struct ManagedRenderTransfers::Impl {
    struct Record {
        uint64_t owner, instance, generation, call, scene, object, birth;
        EntityID entity;
        uint32_t expectedPoints;
        bool world;
        std::vector<math::Vector3> points;
    };
    using Records = std::unordered_map<uint64_t, Record>;
    uint64_t next = 1;
    Records records;

    /// @brief 転送の開始。引数と上限を検査し、記録を作ってトークンを返す。
    ManagedBridgeStatus Begin(const ManagedServiceCall& call, uint64_t birth, ManagedServiceResult& result);
    /// @brief 開始以外の段階を、記録を探して検証したうえで該当の処理へ振り分ける。
    ManagedBridgeStatus Continue(const ManagedServiceCall& call, TransferStep step, uint64_t birth, ManagedServiceResult& result);
    /// @brief 開始以外の段階が指す記録を探し、呼び出し元・対象・Component の寿命の一致を確かめる。
    ManagedBridgeStatus FindRecord(const ManagedServiceCall& call, uint64_t birth, Records::iterator& found);
    /// @brief 記録を破棄して INVALID_ARGUMENT を返す。
    ManagedBridgeStatus Invalid(Records::iterator found);
    /// @brief 点列のページを記録へ追加する。
    ManagedBridgeStatus AppendPage(Records::iterator found, const ManagedServiceCall& call, ManagedServiceResult& result);
    /// @brief 集めた点列を LineRendererComponent へ反映し、記録を破棄する。
    ManagedBridgeStatus Commit(Records::iterator found, const ManagedServiceCall& call, ManagedServiceResult& result);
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
    if (call.integer < 0 || static_cast<uint64_t>(call.integer) > MAX_CONTROL_POINT_BINDINGS) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 記録を作り、点の数だけ領域を確保する。
    const auto points = static_cast<uint32_t>(call.integer);
    Record record{request.ownerId, request.instanceId, request.generation, request.callId,
        call.scene.GetRenderSceneGeneration(), std::bit_cast<uint64_t>(request.integer), birth,
        call.target.GetID(), points, values[0] == 1, {}};
    record.points.reserve(points);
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
    if (record.owner != request.ownerId || record.instance != request.instanceId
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
    uint64_t offset = 0;
    constexpr size_t POINT_FLOATS = 3;
    constexpr size_t MAX_PAGE_FLOATS = 126;
    if (text.size() != 1 || !Offset(text[0], offset) || offset != record.points.size() || values.empty() || values.size() > MAX_PAGE_FLOATS
        || values.size() % POINT_FLOATS || offset > record.expectedPoints || values.size() / POINT_FLOATS > record.expectedPoints - offset
        || std::any_of(values.begin(), values.end(), [](float value) { return !std::isfinite(value); })) {
        return Invalid(found);
    }
    for (size_t index = 0; index < values.size(); index += POINT_FLOATS) {
        record.points.push_back({values[index], values[index + 1], values[index + 2]});
    }
    result = {};
    result.integer = static_cast<int64_t>(record.points.size());
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedRenderTransfers::Impl::Commit(Records::iterator found, const ManagedServiceCall& call,
    ManagedServiceResult& result)
{
    Record& record = found->second;
    if (!call.values.empty() || !call.text.empty() || record.points.size() != record.expectedPoints) {
        return Invalid(found);
    }
    auto* component = call.target.GetComponent<LineRendererComponent>();
    component->points = std::move(record.points);
    component->space = record.world ? LineSpace::World : LineSpace::Local;
    component->pointSourceMode = ControlPointSourceMode::INLINE;
    component->pointRuntimeMode = ControlPointRuntimeMode::LIVE;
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
    const uint64_t birth = call.scene.GetComponentLifetime<LineRendererComponent>(call.target.GetID());
    if (!birth || ManagedObjectControls::IsPendingComponentRemoval(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::LINE_RENDERER))) {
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
