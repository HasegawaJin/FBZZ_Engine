/// @file    ManagedMaterialTransfers.cpp
/// @brief   float64 packet・explicit slot/birth/call fence と shader 型検証。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedMaterialTransfers.hpp"
#include "../../Interop/ManagedPacketRead.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMaterialProxy.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
namespace fbzz::scene::managed_detail {
namespace {
template<typename T> bool Read(std::string_view bytes, size_t& position, T& value)
{
    return ReadManagedValue(bytes, position, value);
}
}
struct ManagedMaterialTransfers::Impl {
    struct Record {
        uint64_t owner, instance, generation, call, scene, birth;
        EntityID entity;
        uint32_t slot;
        bool read;
        uint64_t expected;
        std::string property, material, shader;
        std::vector<double> values;
        bool captured = false;
        MaterialSlot::AuthoringSnapshotPtr slotOwner;
    };
    /// @note インポーターやリフレクションのコールバック後は、変わらない Entity と生成時の識別情報で引き直す。以前に借りた GameObject、コンポーネント、スロットは使わない。
    static ManagedBridgeStatus ValidateOwner(Scene& scene, const Record& record, MaterialComponent*& material, bool opening = false)
    {
        if (record.scene != scene.GetRenderSceneGeneration()) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        auto* target = scene.GetGameObject(record.entity);
        material = target ? target->GetComponent<MaterialComponent>() : nullptr;
        if (!material || ManagedObjectControls::IsPendingComponentRemoval(*target, 29)
            || scene.GetComponentLifetime<MaterialComponent>(record.entity) != record.birth || record.slot >= material->SlotCount()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        const auto snapshot = material->RawSlotAt(record.slot).ReadAuthoring();
        if (!snapshot || !record.slotOwner || snapshot->OwnerToken() != record.slotOwner->OwnerToken()
            || snapshot->Data().materialPath != record.material) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto& row = material->RawSlotAt(record.slot);
        if (!opening && (row.GetMaterialAsset().IsValid() ? row.GetShaderPath() : std::string{}) != record.shader) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return ManagedBridgeStatus::OK;
    }
    using Records = std::unordered_map<uint64_t, Record>;
    /// @brief Run の 1 回の転送の入力。記録を引いて所有者を確かめたあとの状態をまとめる。
    struct Transfer {
        Scene& scene;                        ///< 呼び出しのシーン。
        Script& proxy;                       ///< 対象に束縛済みの Script 文脈。
        const ManagedBridgeRequest& request; ///< 受け取った要求。
        std::string_view bytes;              ///< 入力のバイト列。
        size_t position;                     ///< 入力の読み取り位置。
        uint64_t token;                      ///< 転送トークン。
        MaterialComponent* material;         ///< 検証済みの MaterialComponent。
        Records::iterator found;             ///< 記録。
    };
    uint64_t next = 1;
    Records records;

    /// @brief Open の引数 (フラグ・呼び出し元の識別子・文字列の個数) が正しいか返す。
    static bool OpenArgumentsValid(const ManagedServiceCall& call, bool read);
    /// @brief 読み取りの転送の記録を整える。件数を引けなければ unavailable を true にする。
    ManagedBridgeStatus PrepareRead(const ManagedServiceCall& call, Record& record, MaterialComponent*& material, bool& unavailable);
    /// @brief 書き込みの転送の記録を整える。件数の文字列を読み、値の領域を確保する。
    ManagedBridgeStatus PrepareWrite(const ManagedServiceCall& call, Record& record, MaterialComponent*& material);
    /// @brief チャンク先頭の offset・count・reserved を読み、記録の件数に収まるか確かめる。
    static bool ReadChunkHeader(Transfer& transfer, uint64_t& offset, uint32_t& count);
    /// @brief selector 31: 記録の値のページを出力バッファへ書き出す。
    ManagedBridgeStatus ReadPage(Transfer& transfer, ManagedBridgeReply* rawReply);
    /// @brief selector 31: ネイティブの値を所有する記録へ取り込んでから、ページを書き出す。
    ManagedBridgeStatus CaptureAndReadPage(Transfer& transfer, uint64_t offset, uint32_t count, ManagedBridgeReply& rawReply);
    /// @brief selector 33: 値のチャンクを検査して記録へ追加する。
    ManagedBridgeStatus AppendValues(Transfer& transfer, ManagedServiceResult& result);
    /// @brief selector 34: 集めた値をまとめてマテリアルへ書き込み、記録を破棄する。
    ManagedBridgeStatus WriteValues(Transfer& transfer, ManagedServiceResult& result);
};
ManagedMaterialTransfers::ManagedMaterialTransfers() : m_impl(std::make_unique<Impl>()) {}
ManagedMaterialTransfers::~ManagedMaterialTransfers() = default;

bool ManagedMaterialTransfers::Impl::OpenArgumentsValid(const ManagedServiceCall& call, bool read)
{
    const ManagedBridgeRequest& request = call.request;
    return request.flags == (read ? 1U : 0U) && request.callId && request.instanceId && request.ownerId && request.generation
        && call.values.empty() && call.text.size() == (read ? 1U : 2U) && !call.text[0].empty() && call.text[0].find('\0') == std::string::npos;
}

ManagedBridgeStatus ManagedMaterialTransfers::Impl::PrepareRead(const ManagedServiceCall& call, Record& record,
    MaterialComponent*& material, bool& unavailable)
{
    size_t count = 0;
    const bool available = ScriptProxyFor<ScriptMaterialProxy>(call.view).Instance(record.slot).TryGetValueCount(MaterialPropertyId(record.property), count);
    const auto status = ValidateOwner(call.scene, record, material, true);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    unavailable = !available;
    if (!available) {
        return ManagedBridgeStatus::OK;
    }
    record.expected = count;
    const auto& row = material->RawSlotAt(record.slot);
    record.shader = row.GetMaterialAsset().IsValid() ? row.GetShaderPath() : std::string{};
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedMaterialTransfers::Impl::PrepareWrite(const ManagedServiceCall& call, Record& record, MaterialComponent*& material)
{
    const std::string& count = call.text[1];
    const auto parsed = std::from_chars(count.data(), count.data() + count.size(), record.expected);
    if (parsed.ec != std::errc{} || parsed.ptr != count.data() + count.size() || record.expected > record.values.max_size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 初回の遅延ロードを commit の変更検査と混同しない。ロード callback 後は旧 Component / slot を再利用しない。
    (void)material->SyncRawMaterialAsset(record.slot);
    const auto status = ValidateOwner(call.scene, record, material, true);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    const auto& row = material->RawSlotAt(record.slot);
    record.shader = row.GetMaterialAsset().IsValid() ? row.GetShaderPath() : std::string{};
    record.values.reserve(static_cast<size_t>(record.expected));
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedMaterialTransfers::Open(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = call.request;
    const int64_t slot = call.integer;
    const bool read = request.index == 30;
    if (!Impl::OpenArgumentsValid(call, read)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* material = call.target.GetComponent<MaterialComponent>();
    if (!material || ManagedObjectControls::IsPendingComponentRemoval(call.target, 29)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (slot < 0 || static_cast<uint64_t>(slot) >= material->SlotCount()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (m_impl->records.size() >= 32 || m_impl->next > static_cast<uint64_t>(INT64_MAX)) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    const auto slotSnapshot = material->RawSlotAt(static_cast<size_t>(slot)).ReadAuthoring();
    Impl::Record record{request.ownerId, request.instanceId, request.generation, request.callId, call.scene.GetRenderSceneGeneration(),
        call.scene.GetComponentLifetime<MaterialComponent>(call.target.GetID()), call.target.GetID(), static_cast<uint32_t>(slot), read, 0,
        call.text[0], slotSnapshot->Data().materialPath,
        material->RawSlotAt(static_cast<size_t>(slot)).GetMaterialAsset().IsValid()
            ? material->RawSlotAt(static_cast<size_t>(slot)).GetShaderPath() : std::string{}, {}};
    record.slotOwner = slotSnapshot;
    bool unavailable = false;
    const auto status = read ? m_impl->PrepareRead(call, record, material, unavailable) : m_impl->PrepareWrite(call, record, material);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    if (unavailable) {
        result = {};
        return ManagedBridgeStatus::OK;
    }
    if (m_impl->records.size() >= 32 || m_impl->next > static_cast<uint64_t>(INT64_MAX)) {
        return ManagedBridgeStatus::PENDING_LIMIT;
    }
    const auto token = m_impl->next++;
    const auto count = record.expected;
    m_impl->records.emplace(token, std::move(record));
    result = {};
    result.integer = static_cast<int64_t>(token);
    result.text = {std::to_string(count)};
    return ManagedBridgeStatus::OK;
}

bool ManagedMaterialTransfers::Impl::ReadChunkHeader(Transfer& transfer, uint64_t& offset, uint32_t& count)
{
    uint32_t reserved = 0;
    const Record& record = transfer.found->second;
    return Read(transfer.bytes, transfer.position, offset) && Read(transfer.bytes, transfer.position, count)
        && Read(transfer.bytes, transfer.position, reserved) && !reserved
        && count <= (65536U - 24U) / sizeof(double) && offset <= record.expected && count <= record.expected - offset;
}

ManagedBridgeStatus ManagedMaterialTransfers::Impl::CaptureAndReadPage(Transfer& transfer, uint64_t offset, uint32_t count,
    ManagedBridgeReply& rawReply)
{
    const uint32_t needed = count * static_cast<uint32_t>(sizeof(double));
    const auto ownedRecord = transfer.found->second;
    std::vector<double> capturedValues;
    const bool available = ScriptProxyFor<ScriptMaterialProxy>(transfer.proxy).Instance(ownedRecord.slot).TryGetValues(MaterialPropertyId(ownedRecord.property), capturedValues);
    const auto current = records.find(transfer.token);
    if (current == records.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto status = ValidateOwner(transfer.scene, ownedRecord, transfer.material);
    if (status != ManagedBridgeStatus::OK) {
        records.erase(current);
        return status;
    }
    if (!available || capturedValues.size() != ownedRecord.expected) {
        records.erase(current);
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto& freshRecord = current->second;
    if (!freshRecord.captured) {
        freshRecord.values = std::move(capturedValues);
        freshRecord.captured = true;
    }
    std::memcpy(transfer.request.output, freshRecord.values.data() + static_cast<size_t>(offset), needed);
    rawReply.outputBytes = needed;
    rawReply.integer = static_cast<int64_t>(count);
    rawReply.callId = freshRecord.scene;
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedMaterialTransfers::Impl::ReadPage(Transfer& transfer, ManagedBridgeReply* rawReply)
{
    uint64_t offset = 0;
    uint32_t count = 0;
    if (!ReadChunkHeader(transfer, offset, count)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedBridgeRequest& request = transfer.request;
    const Record& record = transfer.found->second;
    if (!record.read || transfer.bytes.size() != 24 || !rawReply || (count && !request.output)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const uint32_t needed = count * static_cast<uint32_t>(sizeof(double));
    if (request.outputCapacity < needed) {
        rawReply->outputBytes = needed;
        return ManagedBridgeStatus::BUFFER_TOO_SMALL;
    }
    // ネイティブのコールバックをまたぐリフレクション入力は所有する。件数だけを取得して開いた場合も、最初のページまで変換を遅らせる。
    if (needed && !record.captured) {
        return CaptureAndReadPage(transfer, offset, count, *rawReply);
    }
    if (needed) {
        std::memcpy(request.output, record.values.data() + static_cast<size_t>(offset), needed);
    }
    rawReply->outputBytes = needed;
    rawReply->integer = static_cast<int64_t>(count);
    rawReply->callId = record.scene;
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedMaterialTransfers::Impl::AppendValues(Transfer& transfer, ManagedServiceResult& result)
{
    uint64_t offset = 0;
    uint32_t count = 0;
    if (!ReadChunkHeader(transfer, offset, count)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    Record& record = transfer.found->second;
    if (record.read || !count || offset != record.values.size() || transfer.bytes.size() - transfer.position != count * sizeof(double)) {
        records.erase(transfer.found);
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 全件が有限であることを確かめてから、記録へ追加する。
    const size_t start = transfer.position;
    for (uint32_t index = 0; index < count; ++index) {
        double value = 0;
        if (!Read(transfer.bytes, transfer.position, value) || !std::isfinite(value)) {
            records.erase(transfer.found);
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    transfer.position = start;
    for (uint32_t index = 0; index < count; ++index) {
        double value = 0;
        (void)Read(transfer.bytes, transfer.position, value);
        record.values.push_back(value);
    }
    result = {};
    result.integer = static_cast<int64_t>(record.values.size());
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedMaterialTransfers::Impl::WriteValues(Transfer& transfer, ManagedServiceResult& result)
{
    // スロット書き込みの要求を検査し、記録を複製して実行する。
    const Record& record = transfer.found->second;
    if (transfer.request.index != 34 || record.read || transfer.bytes.size() != 8 || record.values.size() != record.expected) {
        records.erase(transfer.found);
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto ownedRecord = record;
    const bool written = ScriptProxyFor<ScriptMaterialProxy>(transfer.proxy).Instance(ownedRecord.slot).SetValues(MaterialPropertyId(ownedRecord.property), ownedRecord.values);
    const auto current = records.find(transfer.token);
    if (current == records.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // 実行後に所有者を確かめ、記録を消して結果を返す。
    const auto status = ValidateOwner(transfer.scene, ownedRecord, transfer.material);
    records.erase(current);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    result = {};
    result.integer = written;
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedMaterialTransfers::Run(Scene& scene, GameObject& target, Script& proxy,
    const ManagedBridgeRequest& request, ManagedServiceResult& result, ManagedBridgeReply* rawReply)
{
    // 入力の先頭 8 バイトの転送トークンから記録を引き、呼び出し元が一致することを確かめる。
    if (!request.input || request.inputBytes < 8) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const std::string_view bytes(request.input, request.inputBytes);
    size_t position = 0;
    uint64_t token = 0;
    if (!Read(bytes, position, token)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = m_impl->records.find(token);
    if (found == m_impl->records.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto& record = found->second;
    if (record.owner != request.ownerId || record.instance != request.instanceId || record.generation != request.generation || record.call != request.callId
        || record.scene != scene.GetRenderSceneGeneration() || record.entity != target.GetID() || request.flags != (record.read ? 1U : 0U)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 対象のマテリアルが転送の開始時と同じ個体であることを確かめる。
    MaterialComponent* material = nullptr;
    const auto ownerStatus = Impl::ValidateOwner(scene, record, material);
    if (ownerStatus != ManagedBridgeStatus::OK) {
        m_impl->records.erase(found);
        return ownerStatus;
    }
    Impl::Transfer transfer{scene, proxy, request, bytes, position, token, material, found};
    switch (request.index) {
    // selector 35: 転送の取り消し。記録を破棄する。
    case 35:
        if (bytes.size() != 8) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        m_impl->records.erase(found);
        result = {};
        return ManagedBridgeStatus::OK;
    // selector 31 と 33: 値のチャンクを、オフセットと個数を検査して読み出す・記録へ追加する。
    case 31:
        return m_impl->ReadPage(transfer, rawReply);
    case 33:
        return m_impl->AppendValues(transfer, result);
    default:
        // selector 34: 集めた値をまとめてマテリアルへ書き込み、記録を破棄する。
        return m_impl->WriteValues(transfer, result);
    }
}
void ManagedMaterialTransfers::CancelOwner(uint64_t owner)
{
    std::erase_if(m_impl->records, [owner](const auto& pair) { return pair.second.owner == owner; });
}
void ManagedMaterialTransfers::RetireGeneration(uint64_t generation)
{
    std::erase_if(m_impl->records, [generation](const auto& pair) { return pair.second.generation == generation; });
}
void ManagedMaterialTransfers::EndCall(uint64_t call)
{
    std::erase_if(m_impl->records, [call](const auto& pair) { return pair.second.call == call; });
}
}
