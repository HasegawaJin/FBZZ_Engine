/// @file    ManagedAssetServices.cpp
/// @brief   GUID 型・要求所有者を検査し、実 async 利用権の状態と解放を扱う。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedAssetServices.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../../Interop/ManagedPacketRead.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMaterialProxy.hpp>
#include <Engine/Scene/Serialization/SceneAssetReferences.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
namespace fbzz::scene::managed_detail {
namespace {
struct TextureRecord {
    uint64_t owner = 0, generation = 0, instance = 0, scene = 0;
    renderer::ResourceEpoch resourceEpoch; ///< 作成時の ResourceManager と世代。
    EntityID entity = EntityID::INVALID;
    renderer::ResourceHandle<renderer::TextureTag> texture;
    uint32_t width = 0, height = 0, pixelBytes = 0;
};
struct TextureReception {
    TextureRecord owner;
    uint64_t call = 0;
    int64_t texture = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0, rowPitch = 0;
    size_t received = 0;
    std::vector<uint8_t> bytes;
};
bool OwnedTexture(const TextureRecord& record, Scene& scene, Script& caller, const ManagedBridgeRequest& request)
{
    const auto* owner = ScriptProxyFor<ScriptSceneProxy>(caller).Self();
    return owner && owner->GetScene() == &scene && record.entity == owner->GetID()
        && record.owner == request.ownerId && record.generation == request.generation
        && record.instance == request.instanceId && record.scene == scene.GetRenderSceneGeneration();
}
renderer::ResourceManager* TextureResources(const TextureRecord& record)
{
    auto* resources = renderer::ResourceLifetime::FindOwner(record.resourceEpoch.GetInstanceId());
    return resources && record.resourceEpoch.IsCurrent(*resources) ? resources : nullptr;
}
bool TextureAvailable(const TextureRecord& record)
{
    auto* resources = TextureResources(record);
    return resources && resources->Get(record.texture);
}
void ReleaseTexture(const TextureRecord& record)
{
    if (auto* resources = TextureResources(record)) {
        resources->Release(record.texture);
    }
}
template<typename T>
bool TextureInteger(std::string_view text, T& value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return !text.empty() && result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
class TextureProxy final : public Script {
public:
    void Bind(Scene& scene, GameObject& target)
    {
        m_scene = &scene;
        m_gameObject = &target;
    }
};
/// @brief アセットサービスが持つ状態。貸し出し・動的テクスチャ・受信中の画像データ。
struct AssetState {
    /// @brief 貸し出し 1 件の所有者と呼び出し元。
    struct Lease {
        Script* caller;
        uint64_t owner, generation, instance, scene;
        EntityID entity;
    };
    std::unordered_map<uint64_t, Lease> leases;
    std::unordered_map<int64_t, TextureRecord> textures;
    std::unordered_map<int64_t, TextureReception> textureReceptions;
    int64_t nextTexture = 1, nextReception = 1;
};
/// @brief テクスチャのマテリアルへの束縛 (Material の TRY_SET_RUNTIME_TEXTURE) かを返す。
bool IsRuntimeTextureBinding(const ManagedBridgeRequest& request)
{
    return request.op == ManagedBridgeOp::SERVICE_MATERIAL && request.index == SelectorNumber(MaterialSelector::TRY_SET_RUNTIME_TEXTURE);
}
/// @brief Assets のテクスチャの操作 (生成から解放まで) かを返す。
bool IsAssetsTextureSelector(const ManagedBridgeRequest& request)
{
    return request.op == ManagedBridgeOp::SERVICE_ASSETS && request.index >= SelectorNumber(AssetsSelector::CREATE_TEXTURE)
        && request.index <= SelectorNumber(AssetsSelector::RELEASE_TEXTURE);
}
/// @brief 動的テクスチャを生成し、C# へ返すトークンを output.integer へ書く。生成できなければ output は空のまま。
ManagedBridgeStatus CreateTexture(AssetState& state, const ManagedServiceCall& call, ManagedServiceResult& output)
{
    const auto& values = call.values;
    if (call.integer || values.size() != 3 || !call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    for (size_t index = 0; index < 3; ++index) {
        if (!std::isfinite(values[index]) || std::trunc(values[index]) != values[index]) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    if (values[0] < 1 || values[0] > 16384 || values[1] < 1 || values[1] > 16384 || values[2] < 0 || values[2] > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* resources = call.scene.GetResourceManager();
    if (!resources || state.nextTexture == (std::numeric_limits<int64_t>::max)()) {
        return ManagedBridgeStatus::OK;
    }
    const auto format = values[2] == 0 ? renderer::DynamicTextureFormat::R8 : renderer::DynamicTextureFormat::RGBA8;
    const auto texture = resources->RenderTargets().CreateDynamicTexture(static_cast<uint32_t>(values[0]), static_cast<uint32_t>(values[1]), format);
    if (texture.IsValid()) {
        const int64_t token = state.nextTexture++;
        const auto& request = call.request;
        state.textures.emplace(token, TextureRecord{request.ownerId, request.generation, request.instanceId,
            call.scene.GetRenderSceneGeneration(), resources->Lifetime().CurrentEpoch(), call.target.GetID(), texture,
            static_cast<uint32_t>(values[0]), static_cast<uint32_t>(values[1]), values[2] == 0 ? 1u : 4u});
        output.integer = token;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 受信済みの画像データを動的テクスチャへ書き込み、成功なら 1 を output.integer へ書く。
ManagedBridgeStatus CommitTextureUpload(AssetState& state, const ManagedServiceCall& call, const TextureReception& reception,
    ManagedServiceResult& output)
{
    if (reception.received != reception.bytes.size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto texture = state.textures.find(reception.texture);
    if (texture == state.textures.end() || !OwnedTexture(texture->second, call.scene, call.caller, call.request)) {
        return ManagedBridgeStatus::OK;
    }
    if (auto* resources = TextureResources(texture->second)) {
        // 動的テクスチャの ITexture::UpdateRegion は、画素を写すか転送し終えてから戻る。受信したバイト列は、この後すぐに捨ててよい。
        if (auto* nativeTexture = resources->Get(texture->second.texture)) {
            output.integer = nativeTexture->UpdateRegion(reception.x, reception.y, reception.width,
                reception.height, reception.bytes.data(), reception.rowPitch) ? 1 : 0;
        }
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 画像データのチャンクを受信中のバッファへ追記し、受信済みのバイト数を output.integer へ書く。
ManagedBridgeStatus ReceiveTextureChunk(TextureReception& reception, std::string_view bytes, size_t offset, ManagedServiceResult& output)
{
    uint64_t byteOffset = 0;
    uint32_t count = 0, reserved = 0;
    if (!ReadManagedValue(bytes, offset, byteOffset) || !ReadManagedValue(bytes, offset, count)
        || !ReadManagedValue(bytes, offset, reserved) || reserved || count == 0 || count != bytes.size() - offset
        || byteOffset != reception.received || count > reception.bytes.size() - reception.received) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    std::memcpy(reception.bytes.data() + reception.received, bytes.data() + offset, count);
    reception.received += count;
    output.integer = static_cast<int64_t>(reception.received);
    return ManagedBridgeStatus::OK;
}
/// @brief 画像データのチャンク送信・確定・取り消し。トークンはパケットの先頭に詰められる。
ManagedBridgeStatus RunTextureUpload(AssetState& state, const ManagedServiceCall& call, ManagedServiceResult& output)
{
    const auto& request = call.request;
    if (request.flags || !request.input || request.inputBytes < 8 || request.inputBytes > kManagedBatchPacketMaxBytes) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const std::string_view bytes(request.input, request.inputBytes);
    size_t offset = 0;
    uint64_t token = 0;
    if (!ReadManagedValue(bytes, offset, token) || token > INT64_MAX) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto found = state.textureReceptions.find(static_cast<int64_t>(token));
    if (found == state.textureReceptions.end()) {
        // 取り消しは、受信が無くても成功として扱う。
        return request.index == SelectorNumber(AssetsSelector::CANCEL_TEXTURE_UPLOAD) ? ManagedBridgeStatus::OK : ManagedBridgeStatus::NOT_FOUND;
    }
    auto& reception = found->second;
    if (reception.call != request.callId || !OwnedTexture(reception.owner, call.scene, call.caller, request)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (request.index == SelectorNumber(AssetsSelector::SEND_TEXTURE_CHUNK)) {
        return ReceiveTextureChunk(reception, bytes, offset, output);
    }
    if (offset != bytes.size()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (request.index == SelectorNumber(AssetsSelector::COMMIT_TEXTURE_UPLOAD)) {
        const ManagedBridgeStatus committed = CommitTextureUpload(state, call, reception, output);
        if (committed != ManagedBridgeStatus::OK) {
            return committed;
        }
    } else {
        output.integer = 1;
    }
    state.textureReceptions.erase(found);
    return ManagedBridgeStatus::OK;
}
/// @brief テクスチャをマテリアルのスロットへ束縛する。対象の MaterialComponent とスロットを確かめる。
ManagedBridgeStatus BindRuntimeTexture(const ManagedServiceCall& call, const TextureRecord& record, ManagedServiceResult& output)
{
    auto* component = call.target.GetComponent<MaterialComponent>();
    if (!component || ManagedObjectControls::IsPendingComponentRemoval(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::MATERIAL))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (call.integer < 0 || static_cast<uint64_t>(call.integer) >= component->SlotCount()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (TextureAvailable(record)) {
        TextureProxy view;
        view.Bind(call.scene, call.target);
        output.integer = ScriptProxyFor<ScriptMaterialProxy>(view).Instance(static_cast<uint32_t>(call.integer)).SetRuntimeTexture(
            MaterialPropertyId(call.text[0]), record.texture, record.resourceEpoch) ? 1 : 0;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief テクスチャの受信を始める。位置・大きさ・行ピッチの引数を検査して、必要な大きさを求める。
ManagedBridgeStatus BeginTextureUpload(AssetState& state, const ManagedServiceCall& call, const TextureRecord& record, int64_t token,
    ManagedServiceResult& output)
{
    const auto& text = call.text;
    if (!call.values.empty() || text.size() != 5) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    TextureReception reception;
    reception.owner = record;
    reception.call = call.request.callId;
    reception.texture = token;
    if (!TextureInteger(text[0], reception.x) || !TextureInteger(text[1], reception.y)
        || !TextureInteger(text[2], reception.width) || !TextureInteger(text[3], reception.height)
        || !TextureInteger(text[4], reception.rowPitch) || reception.width == 0 || reception.height == 0
        || reception.x > record.width || reception.width > record.width - reception.x
        || reception.y > record.height || reception.height > record.height - reception.y
        || reception.rowPitch < static_cast<uint64_t>(reception.width) * record.pixelBytes) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const uint64_t required = static_cast<uint64_t>(reception.height - 1u) * reception.rowPitch
        + static_cast<uint64_t>(reception.width) * record.pixelBytes;
    if (required > INT32_MAX) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (TextureAvailable(record) && state.nextReception != (std::numeric_limits<int64_t>::max)()) {
        reception.bytes.resize(static_cast<size_t>(required));
        const int64_t receptionToken = state.nextReception++;
        state.textureReceptions.emplace(receptionToken, std::move(reception));
        output.integer = receptionToken;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief テクスチャの有効確認と解放。引数は無い。
ManagedBridgeStatus RunTextureValidOrRelease(AssetState& state, const ManagedServiceCall& call, const TextureRecord& record, int64_t token,
    ManagedServiceResult& output)
{
    if (!call.values.empty() || !call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (call.request.index == SelectorNumber(AssetsSelector::IS_TEXTURE_VALID)) {
        output.integer = TextureAvailable(record) ? 1 : 0;
        return ManagedBridgeStatus::OK;
    }
    std::erase_if(state.textureReceptions, [token](const auto& entry) { return entry.second.texture == token; });
    ReleaseTexture(record);
    state.textures.erase(token);
    output.integer = 1;
    return ManagedBridgeStatus::OK;
}
/// @brief 既存のテクスチャをトークンで引き当て、所有者が呼び出し元であることを確かめてから操作する。
ManagedBridgeStatus RunTextureByToken(AssetState& state, const ManagedServiceCall& call, bool binding, ManagedServiceResult& output)
{
    const auto& request = call.request;
    int64_t token = call.integer;
    if (binding) {
        if (!call.values.empty() || call.text.size() != 2 || call.text[0].empty() || call.text[0].find('\0') != std::string::npos
            || !TextureInteger(call.text[1], token) || token <= 0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    const auto found = state.textures.find(token);
    if (found == state.textures.end()) {
        return ManagedBridgeStatus::OK;
    }
    const TextureRecord record = found->second;
    if (!OwnedTexture(record, call.scene, call.caller, request)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (binding) {
        return BindRuntimeTexture(call, record, output);
    }
    if (request.index == SelectorNumber(AssetsSelector::BEGIN_TEXTURE_UPLOAD)) {
        return BeginTextureUpload(state, call, record, token, output);
    }
    if (request.index == SelectorNumber(AssetsSelector::IS_TEXTURE_VALID) || request.index == SelectorNumber(AssetsSelector::RELEASE_TEXTURE)) {
        return RunTextureValidOrRelease(state, call, record, token, output);
    }
    return ManagedBridgeStatus::INVALID_ARGUMENT;
}
/// @brief 動的テクスチャの操作とマテリアルへの束縛を、Play 中の呼び出しと所有者を検査してから振り分ける。
ManagedBridgeStatus RunTexture(AssetState& state, const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const auto& request = call.request;
    const bool binding = IsRuntimeTextureBinding(request);
    if ((!binding && !IsAssetsTextureSelector(request)) || request.flags != (request.index == SelectorNumber(AssetsSelector::IS_TEXTURE_VALID) ? 1u : 0u)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 契約の READ は ANY としか書けないが、Assets は読み取りも含めて Play 中だけ受け付ける。
    if (!Script::IsInPlayMode() || !request.ownerId || !request.instanceId || !request.generation
        || (!binding && ScriptProxyFor<ScriptSceneProxy>(call.caller).Self() != &call.target)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    ManagedServiceResult output;
    ManagedBridgeStatus status = ManagedBridgeStatus::OK;
    if (request.index == SelectorNumber(AssetsSelector::CREATE_TEXTURE)) {
        status = CreateTexture(state, call, output);
    } else if (request.index >= SelectorNumber(AssetsSelector::SEND_TEXTURE_CHUNK) && request.index <= SelectorNumber(AssetsSelector::CANCEL_TEXTURE_UPLOAD)) {
        status = RunTextureUpload(state, call, output);
    } else {
        status = RunTextureByToken(state, call, binding, output);
    }
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
/// @brief シーン名の引数 (整数なし・数値なし・空でない文字列 1 つ) の形かを返す。
bool IsSceneNameArguments(const ManagedServiceCall& call)
{
    return !call.integer && call.values.empty() && call.text.size() == 1 && !call.text[0].empty() && call.text[0].find('\0') == std::string::npos;
}
/// @brief 貸し出しの要求の種類 (0 テクスチャ・1 マテリアル・2 モデル) が指すアセットの種類を返す。
SceneAssetKind ExpectedAssetKind(int64_t kind)
{
    if (kind == 0) {
        return SceneAssetKind::Texture;
    }
    return kind == 1 ? SceneAssetKind::Material : SceneAssetKind::Model;
}
/// @brief アセットの貸し出しを要求する。種類と GUID を検査してから要求を登録する。種類が合わなければ output は空のまま。
ManagedBridgeStatus RequestLease(AssetState& state, const ManagedServiceCall& call, ManagedServiceResult& output)
{
    const auto& text = call.text;
    if (call.integer < 0 || call.integer > 2 || call.values.size() != 1 || (call.values[0] != 0 && call.values[0] != 1) || text.size() != 1
        || !text[0].starts_with("guid:") || text[0].find('\0') != std::string::npos) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto reference = ClassifySceneAssetReference(text[0], [](std::string_view guid) { return asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(guid)); });
    // 要求の種類 (0 テクスチャ・1 マテリアル・2 モデル) と、GUID の指す種類が一致しなければならない。
    if (!reference || reference->kind != ExpectedAssetKind(call.integer)) {
        return ManagedBridgeStatus::OK;
    }
    const uint64_t token = call.caller.assets.Request(text[0], call.values[0] != 0);
    if (token) {
        const auto& request = call.request;
        state.leases.emplace(token, AssetState::Lease{&call.caller, request.ownerId, request.generation, request.instanceId,
            call.scene.GetRenderSceneGeneration(), call.target.GetID()});
    }
    output.integer = std::bit_cast<int64_t>(token);
    return ManagedBridgeStatus::OK;
}
/// @brief 貸し出しの状態を output へ書く。
void WriteLeaseStatus(uint64_t token, ManagedServiceResult& output)
{
    const auto status = asset::AssetStreamer::Engine().GetLeaseStatus(token);
    output.integer = status.publishedRevision;
    output.values = {static_cast<float>(status.state), static_cast<float>(status.error), status.updateFailed ? 1.f : 0.f,
        static_cast<float>(status.residentQuality), static_cast<float>(status.desiredQuality)};
    output.text = {std::to_string(status.residentBytes), status.message};
}
/// @brief 既存の貸し出しの状態の取得・品質の変更・やり直し・解放。呼び出し元と所有者の世代が一致することを確かめる。
ManagedBridgeStatus RunLeaseOperation(AssetState& state, const ManagedServiceCall& call, ManagedServiceResult& output)
{
    const auto selector = static_cast<AssetsSelector>(call.request.index);
    if (!call.values.empty() || call.text.size() != (selector == AssetsSelector::SET_LEASE_QUALITY ? 1U : 0U)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const uint64_t token = std::bit_cast<uint64_t>(call.integer);
    const auto found = state.leases.find(token);
    if (found == state.leases.end()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const auto& owned = found->second;
    const auto& request = call.request;
    if (owned.caller != &call.caller || owned.owner != request.ownerId || owned.generation != request.generation || owned.instance != request.instanceId
        || owned.scene != call.scene.GetRenderSceneGeneration() || owned.entity != call.target.GetID()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (selector == AssetsSelector::GET_LEASE_STATUS) {
        WriteLeaseStatus(token, output);
    } else if (selector == AssetsSelector::SET_LEASE_QUALITY) {
        int quality = 0;
        const std::string& text = call.text[0];
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), quality);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || quality < 0 || quality > 255) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        call.caller.assets.SetQuality(token, quality);
    } else if (selector == AssetsSelector::RETRY_LEASE) {
        output.integer = call.caller.assets.Retry(token);
    } else {
        call.caller.assets.Release(token);
        state.leases.erase(found);
        output.integer = 1;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 貸し出し・シーンの先読みの selector を処理関数へ振り分ける。
ManagedBridgeStatus RunLeaseSelector(AssetState& state, const ManagedServiceCall& call, ManagedServiceResult& output)
{
    switch (static_cast<AssetsSelector>(call.request.index)) {
    case AssetsSelector::REQUEST_LEASE:
        return RequestLease(state, call, output);
    case AssetsSelector::PREFETCH_SCENE:
        if (!IsSceneNameArguments(call)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = call.caller.assets.PrefetchScene(call.text[0]) ? 1 : 0;
        return ManagedBridgeStatus::OK;
    case AssetsSelector::GET_SCENE_PREFETCH_PROGRESS:
        if (!IsSceneNameArguments(call)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {call.caller.assets.GetScenePrefetchProgress(call.text[0])};
        return ManagedBridgeStatus::OK;
    default:
        return RunLeaseOperation(state, call, output);
    }
}
}
struct ManagedAssetServices::Impl : AssetState { };
ManagedAssetServices::ManagedAssetServices() : m_impl(std::make_unique<Impl>()) {}
ManagedAssetServices::~ManagedAssetServices() {
    for (const auto& [token, _] : m_impl->leases) {
        asset::AssetStreamer::Engine().ReleaseLease(token);
    }
    for (const auto& [_, texture] : m_impl->textures) {
        ReleaseTexture(texture);
    }
}

/// @brief テクスチャの操作か、貸し出し・シーンの先読みの操作かを判別して処理する。
ManagedBridgeStatus ManagedAssetServices::Run(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const auto& request = call.request;
    if (IsAssetsTextureSelector(request) || IsRuntimeTextureBinding(request)) {
        return RunTexture(*m_impl, call, result);
    }
    if (ScriptProxyFor<ScriptSceneProxy>(call.caller).Self() != &call.target || !request.ownerId || !request.generation || !request.instanceId) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 宣言された selector だけを受け付け、読み取りか書き込みかは属性表と一致しなければならない。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (request.flags > 1 || !info || (request.flags == 1) != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 契約の READ は ANY としか書けないが、Assets は読み取りも含めて Play 中だけ受け付ける。
    if (!Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    ManagedServiceResult output;
    const ManagedBridgeStatus status = RunLeaseSelector(*m_impl, call, output);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
void ManagedAssetServices::CancelOwner(uint64_t owner, Script* caller) {
    std::erase_if(m_impl->textureReceptions, [owner](const auto& entry) { return entry.second.owner.owner == owner; });
    for (auto it = m_impl->textures.begin(); it != m_impl->textures.end();) {
        if (it->second.owner != owner) {
            ++it;
            continue;
        }
        ReleaseTexture(it->second);
        it = m_impl->textures.erase(it);
    }
    for (auto it = m_impl->leases.begin(); it != m_impl->leases.end();) {
        if (it->second.owner != owner) {
            ++it;
            continue;
        }
        if (caller && caller == it->second.caller) {
            caller->assets.Release(it->first);
        }
        else {
            asset::AssetStreamer::Engine().ReleaseLease(it->first);
        }
        it = m_impl->leases.erase(it);
    }
}
void ManagedAssetServices::RetireGeneration(uint64_t generation) {
    std::erase_if(m_impl->textureReceptions, [generation](const auto& entry) { return entry.second.owner.generation == generation; });
    for (auto it = m_impl->textures.begin(); it != m_impl->textures.end();) {
        if (it->second.generation != generation) {
            ++it;
            continue;
        }
        ReleaseTexture(it->second);
        it = m_impl->textures.erase(it);
    }
    for (auto it = m_impl->leases.begin(); it != m_impl->leases.end();) {
        if (it->second.generation != generation) {
            ++it;
            continue;
        }
        asset::AssetStreamer::Engine().ReleaseLease(it->first);
        it = m_impl->leases.erase(it);
    }
}
void ManagedAssetServices::EndCall(uint64_t call)
{
    std::erase_if(m_impl->textureReceptions, [call](const auto& entry) { return entry.second.call == call; });
}
}
