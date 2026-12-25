/// @file    ManagedServicesBridge.cpp
/// @brief   固定値 packet の検証と既存 native ScriptProxy への型付き転送。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include "ManagedServicesBridge.hpp"
#include "ManagedServiceCall.hpp"
#include "../Interop/ManagedPacketRead.hpp"
#include "../Objects/ManagedObjectControls.hpp"
#include "Persistence/ManagedMaterialServices.hpp"
#include "Persistence/ManagedStoreServices.hpp"
#include "Persistence/ManagedStoreTransfers.hpp"
#include "Rendering/ManagedMaterialTransfers.hpp"
#include "Physics/ManagedPhysicsBridge.hpp"
#include "ManagedRuntimeServices.hpp"
#include "Gameplay/ManagedWorldFamilyServices.hpp"
#include "Rendering/ManagedRenderService.hpp"
#include "Physics/ManagedJointService.hpp"
#include "Physics/ManagedJointTransfers.hpp"
#include "Persistence/ManagedAssetServices.hpp"
#include "ManagedComponentServices.hpp"
#include "Physics/ManagedRagdollControls.hpp"
#include "Audio/ManagedServiceAudio.hpp"
#include "ManagedServiceRoutes.hpp"
#include "ManagedServiceSelectors.hpp"
#include "Physics/ManagedRagdollTransfers.hpp"
#include "Rendering/ManagedRenderComponentServices.hpp"
#include "Rendering/ManagedRenderTransfers.hpp"
#include "Rendering/ManagedParticleServices.hpp"
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <bit>
#include <optional>
#include <charconv>
#include <cmath>

namespace fbzz::scene::managed_detail {
namespace {

/// @brief C# service 呼び出しが ScriptProxy を使うために借りる、callback を駆動しない Script 文脈。
/// @note ScriptProxy は Script* を通して実行スコープの照合を行い、Script が所有する音声ループ (m_ownedAudioLoops) を操作する。service 呼び出しはゲーム Script の外で届くため、Scene と対象だけを束ねた最小の Script を 1 つ持ち、`ScriptProxyFor<ScriptUIProxy>(view)` のように都度プロキシを構築する。
/// @see Docs/design/csharp-scripting.md «ScriptProxy と生成する API»
class ManagedServiceScriptView final : public Script {
public:
    /// @note callback を駆動しない facade 専用文脈。Profiler 登録や作者 lifecycle は発生させない。
    void Bind(Scene& scene, GameObject& target)
    {
        m_scene = &scene;
        m_gameObject = &target;
    }
    void Clear()
    {
        m_scene = nullptr;
        m_gameObject = nullptr;
    }
};

/// @brief ManagedServiceScriptView へ Scene と対象を借りる間だけ結び付ける RAII。
/// @note スクリプトのライフサイクルを駆動せず、経路の終了時に借用した Scene と対象を解除する。
class ManagedServiceBindingScope {
public:
    ManagedServiceBindingScope(ManagedServiceScriptView& view, Scene& scene, GameObject& target) : m_view(view)
    {
        m_view.Bind(scene, target);
    }

    ~ManagedServiceBindingScope() { m_view.Clear(); }
    ManagedServiceBindingScope(const ManagedServiceBindingScope&) = delete;
    ManagedServiceBindingScope& operator=(const ManagedServiceBindingScope&) = delete;

private:
    ManagedServiceScriptView& m_view;
};

bool Parse(const ManagedBridgeRequest& request, ManagedServiceArguments& arguments)
{
    if (!request.input || request.inputBytes < 24 || request.inputBytes > 1048576 || request.flags > 1) {
        return false;
    }
    const std::string_view bytes(request.input, request.inputBytes);
    size_t offset = 0;
    uint32_t floats = 0, strings = 0;
    uint32_t floatCapacity = 128;
    if (request.op == ManagedBridgeOp::SERVICE_RAGDOLL && request.index == SelectorNumber(RagdollSelector::APPLY_DRIVE_PROFILE)) {
        floatCapacity = 1 + RAGDOLL_DRIVE_PROFILE_MAX_BODIES * RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS;
    }
    if (!ReadManagedValue(bytes, offset, arguments.relatedId) || !ReadManagedValue(bytes, offset, arguments.integer)
        || !ReadManagedValue(bytes, offset, floats) || !ReadManagedValue(bytes, offset, strings) || floats > floatCapacity || strings > 128) {
        return false;
    }
    arguments.values.resize(floats);
    for (float& value : arguments.values) if (!ReadManagedValue(bytes, offset, value) || !std::isfinite(value)) return false;
    for (uint32_t index = 0; index < strings; ++index) {
        uint32_t length = 0;
        if (!ReadManagedValue(bytes, offset, length) || length > bytes.size() - offset) {
            return false;
        }
        arguments.text.emplace_back(bytes.substr(offset, length));
        offset += length;
    }
    return offset == bytes.size();
}

}

namespace {
/// @brief Bridge が所有するサービス群。経路の関数から参照できるよう Impl の外に置く。
struct BridgeServices {
    ManagedRagdollTransfers ragdollTransfers;
    ManagedRenderTransfers renderTransfers;
    ManagedAssetServices assetServices;
    ManagedJointTransfers jointTransfers;
    ManagedStoreTransfers storeTransfers;
    ManagedMaterialTransfers materialTransfers;
    ManagedRuntimeServices runtimeServices;
    ManagedServiceScriptView view;
    ManagedPhysicsBridge physics;
    ManagedServiceAudio audio;
};
/// @brief 1 回の service 呼び出しを経路へ渡すための入力。
struct BridgeCall {
    const ManagedServiceCall& call;           ///< 呼び出しの共通の入力。
    const ManagedServiceArguments& arguments; ///< 解釈済みのパケット。経路の判定の前に解釈する経路では空。
    bool collisionCallback;                   ///< 衝突コールバックの中の呼び出しなら true。
};
/// @brief 経路が要求を扱ったときだけ、その結果の status を持つ。扱わなければ nullopt。
using RouteResult = std::optional<ManagedBridgeStatus>;
/// @brief op と selector の組から要求を扱うかを判定し、扱うなら処理して結果を返す経路。
using Route = RouteResult (*)(BridgeServices&, const BridgeCall&, ManagedServiceResult&);
/// @brief selector 番号が [first, last] の範囲に入るかを返す。
bool IndexIn(const ManagedBridgeRequest& request, uint32_t first, uint32_t last)
{
    return request.index >= first && request.index <= last;
}
/// @brief Save と Config を 1 つにまとめて呼ぶ判定。2 つは同じ番号を宣言する。
bool IsStoreOp(const ManagedBridgeRequest& request)
{
    return request.op == ManagedBridgeOp::SERVICE_SAVE || request.op == ManagedBridgeOp::SERVICE_CONFIG;
}
/// @brief 関連オブジェクトの有無が、パケットの関連 ID の有無と食い違っていないかを返す。
bool RelatedMatches(const BridgeCall& b)
{
    return (b.arguments.relatedId != 0) == (b.call.related != nullptr);
}
/// @brief Assets のテクスチャ転送の各操作。関連オブジェクトを取らず、パケットの解釈の前に扱う。
RouteResult RouteTextureChunk(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    if (call.request.op != ManagedBridgeOp::SERVICE_ASSETS
        || !IndexIn(call.request, SelectorNumber(AssetsSelector::SEND_TEXTURE_CHUNK), SelectorNumber(AssetsSelector::CANCEL_TEXTURE_UPLOAD))) {
        return std::nullopt;
    }
    if (call.related) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return s.assetServices.Run(call, result);
}
/// @brief Material のテクスチャ転送 (selector 33〜35)。パケットの解釈の前に扱う。
RouteResult RouteMaterialChunk(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    if (call.request.op != ManagedBridgeOp::SERVICE_MATERIAL || !IndexIn(call.request, 33, 35)) {
        return std::nullopt;
    }
    if (call.related) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
    return s.materialTransfers.Run(call.scene, call.target, s.view, call.request, result);
}
/// @brief Save と Config の転送の各操作。Save の名前で番号を比べる。パケットの解釈の前に扱う。
RouteResult RouteStoreChunk(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    if (!IsStoreOp(call.request)
        || !IndexIn(call.request, SelectorNumber(SaveSelector::SEND_TRANSFER_CHUNK), SelectorNumber(SaveSelector::CANCEL_TRANSFER))) {
        return std::nullopt;
    }
    if (call.related) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return s.storeTransfers.Run(call.scene, call.target, call.request, result);
}
/// @brief 手続き Mesh の形状の受け取り。入力は頂点と添字のバイト列なので、パケットの解釈の前に扱う。
RouteResult RouteMeshGeometry(BridgeServices&, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& request = b.call.request;
    if (request.op != ManagedBridgeOp::SERVICE_MESH
        || !IndexIn(request, SelectorNumber(MeshRendererSelector::REPLACE_GEOMETRY), SelectorNumber(MeshRendererSelector::UPDATE_VERTICES))) {
        return std::nullopt;
    }
    return RunRenderComponentServices(b.call, result);
}
/// @brief 標準 Component 用のサービス (Line〜Instances)。転送の経路・描画の経路・それ以外へ振り分ける。
RouteResult RouteComponentServices(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    const auto& request = call.request;
    if (request.op < ManagedBridgeOp::SERVICE_LINE || request.op > ManagedBridgeOp::SERVICE_INSTANCES) {
        return std::nullopt;
    }
    if (!RelatedMatches(b)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
    if (ManagedRagdollTransfers::Handles(request)) {
        return call.related ? ManagedBridgeStatus::INVALID_ARGUMENT : s.ragdollTransfers.Run(call, result);
    }
    if (ManagedRenderTransfers::Handles(request)) {
        if (call.related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return s.renderTransfers.Run(call, result);
    }
    if (request.op <= ManagedBridgeOp::SERVICE_SKINNED_MESH || request.op == ManagedBridgeOp::SERVICE_INSTANCES) {
        return RunRenderComponentServices(call, result);
    }
    return RunComponentServices(call, result);
}
/// @brief Assets のサービスと Material のランタイムテクスチャの設定。関連オブジェクトを取らない専用の経路。
RouteResult RouteAssets(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& request = b.call.request;
    const bool runtimeTexture = request.op == ManagedBridgeOp::SERVICE_MATERIAL && request.index == SelectorNumber(MaterialSelector::TRY_SET_RUNTIME_TEXTURE);
    if (request.op != ManagedBridgeOp::SERVICE_ASSETS && !runtimeTexture) {
        return std::nullopt;
    }
    if (b.call.related || b.arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return s.assetServices.Run(b.call, result);
}
/// @brief Joint の鎖の転送の開始。
RouteResult RouteJointChain(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    if (b.call.request.op != ManagedBridgeOp::SERVICE_JOINT || b.call.request.index != SelectorNumber(JointSelector::BEGIN_CHAIN)) {
        return std::nullopt;
    }
    if (b.call.related || b.arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return s.jointTransfers.Begin(b.call, result);
}
/// @brief Joint のその他の操作。
RouteResult RouteJoint(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    if (b.call.request.op != ManagedBridgeOp::SERVICE_JOINT) {
        return std::nullopt;
    }
    if (b.call.integer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedServiceBindingScope binding(s.view, b.call.scene, b.call.target);
    return RunManagedJointService(b.call, result);
}
/// @brief Render と Display。呼び出し元自身を対象にした場合だけ受け付ける。
RouteResult RouteSelfTargeted(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    const bool render = call.request.op == ManagedBridgeOp::SERVICE_RENDER;
    if (!render && call.request.op != ManagedBridgeOp::SERVICE_DISPLAY) {
        return std::nullopt;
    }
    if (call.related || b.arguments.relatedId || ScriptProxyFor<ScriptSceneProxy>(call.caller).Self() != &call.target) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
    if (render) {
        return RunManagedRenderService(call, result);
    }
    return RunManagedDisplayService(call, result);
}
/// @brief Material の値の転送 (selector 30 と 32)。
RouteResult RouteMaterialOpen(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    if (call.request.op != ManagedBridgeOp::SERVICE_MATERIAL || (call.request.index != 30 && call.request.index != 32)) {
        return std::nullopt;
    }
    if (b.arguments.relatedId || call.related) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
    return s.materialTransfers.Open(call, result);
}
/// @brief Save と Config の文字列・文書の転送の開始。
RouteResult RouteStoreBegin(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& request = b.call.request;
    if (!IsStoreOp(request)
        || (request.index != SelectorNumber(SaveSelector::BEGIN_STRING_TRANSFER) && request.index != SelectorNumber(SaveSelector::BEGIN_DOCUMENT_TRANSFER))) {
        return std::nullopt;
    }
    if (b.arguments.relatedId || b.call.related) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return s.storeTransfers.Begin(b.call, result);
}
/// @brief Material から Config までのサービス。
RouteResult RouteMaterialToConfig(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    if (call.request.op < ManagedBridgeOp::SERVICE_MATERIAL || call.request.op > ManagedBridgeOp::SERVICE_CONFIG) {
        return std::nullopt;
    }
    if (b.arguments.relatedId || call.related) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
    if (call.request.op == ManagedBridgeOp::SERVICE_MATERIAL) {
        return RunManagedMaterialService(call, result);
    }
    return RunManagedStoreService(call.request, call.integer, call.values, call.text, result);
}
/// @brief Cursor から Scene までのサービス。Particle の 13 番以降だけは Particle のサービスが扱う。
RouteResult RouteCursorToScene(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    if (call.request.op < ManagedBridgeOp::SERVICE_CURSOR || call.request.op > ManagedBridgeOp::SERVICE_SCENE) {
        return std::nullopt;
    }
    if (b.arguments.relatedId || call.related) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (call.request.op == ManagedBridgeOp::SERVICE_PARTICLE && call.request.index >= SelectorNumber(ParticleSelector::GET_EMIT_POSITION)) {
        const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
        return RunParticleServices(call, result);
    }
    return s.runtimeServices.Run(call, result);
}
/// @brief Terrain から Sequence までのサービス。
RouteResult RouteWorldFamily(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    const auto& call = b.call;
    if (call.request.op < ManagedBridgeOp::SERVICE_TERRAIN || call.request.op > ManagedBridgeOp::SERVICE_SEQUENCE) {
        return std::nullopt;
    }
    if (!RelatedMatches(b)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
    return RunWorldFamilyServices(call, result);
}
/// @brief パケットの解釈の前に扱う経路。順に試し、最初に要求を扱った経路の結果を使う。
constexpr Route PRE_PARSE_ROUTES[] = {RouteTextureChunk, RouteMaterialChunk, RouteStoreChunk, RouteMeshGeometry};
/// @brief パケットを解釈した後に扱う経路。順序が意味を持つ (狭い条件の経路が先)。
constexpr Route POST_PARSE_ROUTES[] = {RouteComponentServices, RouteAssets, RouteJointChain, RouteJoint, RouteSelfTargeted,
    RouteMaterialOpen, RouteStoreBegin, RouteMaterialToConfig, RouteCursorToScene, RouteWorldFamily};
/// @brief 経路の表を順に試し、要求を扱った最初の経路の結果を返す。
template <size_t N>
RouteResult TryRoutes(const Route (&routes)[N], BridgeServices& s, const BridgeCall& b, ManagedServiceResult& result)
{
    for (const Route route : routes) {
        const RouteResult handled = route(s, b, result);
        if (handled) {
            return handled;
        }
    }
    return std::nullopt;
}
/// @brief 所有者サービスが操作する Component の種類を返す。Component を要求しないなら 0。
uint32_t OwnerComponentKind(const ManagedServiceCall& call)
{
    switch (call.request.op) {
    case ManagedBridgeOp::SERVICE_ANIMATOR:
        return 5;
    case ManagedBridgeOp::SERVICE_CAMERA:
        return 8;
    case ManagedBridgeOp::SERVICE_NAVIGATION:
        return 9;
    case ManagedBridgeOp::SERVICE_CHARACTER:
        return 10;
    case ManagedBridgeOp::COLLIDER_READ:
    case ManagedBridgeOp::COLLIDER_WRITE:
    case ManagedBridgeOp::COLLIDER_COMMAND:
        return call.integer > 0 && call.integer < 32 ? static_cast<uint32_t>(call.integer) : 0;
    case ManagedBridgeOp::PHYSICS_BODY_READ_ROTATION:
    case ManagedBridgeOp::PHYSICS_BODY_WRITE_ROTATION:
        return 1;
    case ManagedBridgeOp::SERVICE_AUDIO:
        return IsAudioSourceSelector(call.request.index) ? static_cast<uint32_t>(ManagedNativeComponentKind::AUDIO_SOURCE) : 0;
    default:
        return 0;
    }
}
/// @brief 所有者サービスも、予約除去中の row を proxy 経由で読まない。global/2D 操作は row を要求しない。
/// @return 対象が削除予約中なら NOT_FOUND、そうでなければ OK。
ManagedBridgeStatus CheckOwnerRowAlive(const ManagedServiceCall& call)
{
    if (call.request.op == ManagedBridgeOp::SERVICE_UI && IsManagedUiServicePendingRemoval(call.scene, call.target, call.request.index)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    const uint32_t kind = OwnerComponentKind(call);
    if (kind && ManagedObjectControls::IsPendingComponentRemoval(call.target, kind)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief コライダーの読み書きと命令を、引数を検査してから物理サービスへ渡す。
ManagedBridgeStatus RunColliderService(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& output)
{
    const auto& call = b.call;
    const bool command = call.request.op == ManagedBridgeOp::COLLIDER_COMMAND;
    const bool writing = call.request.op == ManagedBridgeOp::COLLIDER_WRITE;
    // 命令のフラグは 0、読み書きは書き込みが 0・読み取りが 1。
    const uint32_t expectedFlags = writing || command ? 0u : 1u;
    const bool badFlags = call.request.flags != expectedFlags;
    if (badFlags || call.integer < 0 || call.integer > UINT32_MAX || b.arguments.relatedId) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto kind = static_cast<uint32_t>(call.integer);
    return command ? s.physics.RunColliderCommand(call, kind, output) : s.physics.RunCollider(call, kind, writing, output);
}
/// @brief 物理ボディの回転の読み書きを、引数を検査してから物理サービスへ渡す。
ManagedBridgeStatus RunRotationService(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& output)
{
    const auto& call = b.call;
    const bool writing = call.request.op == ManagedBridgeOp::PHYSICS_BODY_WRITE_ROTATION;
    if (call.request.flags != (writing ? 0u : 1u) || call.request.index || call.integer || b.arguments.relatedId || !call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return s.physics.RunRotation(call.target, writing, call.values, output, call.fixedUpdate);
}
/// @brief Animator・Audio・UI・Camera・Navigation・Character のサービスを種類ごとに呼ぶ。
ManagedBridgeStatus RunOwnerComponentService(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& output)
{
    const auto& call = b.call;
    const ManagedServiceBindingScope binding(s.view, call.scene, call.target);
    switch (call.request.op) {
    case ManagedBridgeOp::SERVICE_ANIMATOR:
        return RunManagedAnimatorService(s.view, call.target, call.request, b.arguments, output);
    case ManagedBridgeOp::SERVICE_AUDIO:
        return s.audio.Run(call, b.arguments, output);
    case ManagedBridgeOp::SERVICE_UI:
        return RunManagedUiService(s.view, call.target, call.request, b.arguments, output);
    case ManagedBridgeOp::SERVICE_CAMERA:
        return RunManagedCameraService(s.view, call.target, call.request, b.arguments, output);
    case ManagedBridgeOp::SERVICE_NAVIGATION:
        return RunManagedNavigationService(s.physics, call, b.arguments, output);
    case ManagedBridgeOp::SERVICE_CHARACTER:
        return RunManagedCharacterService(call.target, call.request, b.arguments, output, call.fixedUpdate, b.collisionCallback);
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}
/// @brief 所有者サービスを呼び出し、結果を output へ集める。
ManagedBridgeStatus RunOwnerServices(BridgeServices& s, const BridgeCall& b, ManagedServiceResult& output)
{
    const ManagedBridgeStatus alive = CheckOwnerRowAlive(b.call);
    if (alive != ManagedBridgeStatus::OK) {
        return alive;
    }
    switch (b.call.request.op) {
    case ManagedBridgeOp::COLLIDER_READ:
    case ManagedBridgeOp::COLLIDER_WRITE:
    case ManagedBridgeOp::COLLIDER_COMMAND:
        return RunColliderService(s, b, output);
    case ManagedBridgeOp::PHYSICS_BODY_READ_ROTATION:
    case ManagedBridgeOp::PHYSICS_BODY_WRITE_ROTATION:
        return RunRotationService(s, b, output);
    default:
        return RunOwnerComponentService(s, b, output);
    }
}
/// @brief 出力に非有限値が混ざっていないことと、返すオブジェクトが同じシーンのものであることを確かめる。
ManagedBridgeStatus ValidateOutput(const ManagedServiceResult& output, const Scene& scene)
{
    for (float value : output.values) {
        if (!std::isfinite(value)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    if (output.object && (!output.object->IsValid() || output.object->GetScene() != &scene)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    return ManagedBridgeStatus::OK;
}
} // namespace
struct ManagedServicesBridge::Impl : BridgeServices { };

ManagedServicesBridge::ManagedServicesBridge() : m_impl(std::make_unique<Impl>()) { }
ManagedServicesBridge::~ManagedServicesBridge() = default;

void ManagedServicesBridge::CancelCursorOwner(uint64_t ownerId)
{
    m_impl->runtimeServices.CancelOwner(ownerId);
}

bool ManagedServicesBridge::CursorOwner(const ManagedBridgeRequest& request, uint64_t& ownerId)
{
    ManagedServiceArguments arguments;
    if (!Parse(request, arguments)) {
        return false;
    }
    if (request.index == SelectorNumber(CursorSelector::PUSH_REQUEST)) {
        ownerId = std::bit_cast<uint64_t>(arguments.integer);
        return ownerId != 0;
    }
    if (request.index > SelectorNumber(CursorSelector::IS_REQUEST_ACTIVE) || arguments.text.size() != 1) {
        return false;
    }
    const auto& text = arguments.text[0];
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), ownerId);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && ownerId != 0;
}

void ManagedServicesBridge::CancelOwner(uint64_t ownerId, Script* caller)
{
    m_impl->storeTransfers.CancelOwner(ownerId);
    m_impl->ragdollTransfers.CancelOwner(ownerId);
    m_impl->renderTransfers.CancelOwner(ownerId);
    m_impl->assetServices.CancelOwner(ownerId, caller);
    m_impl->jointTransfers.CancelOwner(ownerId);
    m_impl->materialTransfers.CancelOwner(ownerId);
    m_impl->runtimeServices.CancelOwner(ownerId);
    m_impl->audio.CancelOwner(ownerId, caller, m_impl->view);
}

void ManagedServicesBridge::RetireGeneration(uint64_t generation)
{
    m_impl->storeTransfers.RetireGeneration(generation);
    m_impl->ragdollTransfers.RetireGeneration(generation);
    m_impl->renderTransfers.RetireGeneration(generation);
    m_impl->assetServices.RetireGeneration(generation);
    m_impl->jointTransfers.RetireGeneration(generation);
    m_impl->materialTransfers.RetireGeneration(generation);
    m_impl->runtimeServices.RetireGeneration(generation);
    m_impl->audio.RetireGeneration(generation, m_impl->view);
}

/// @brief 対象を検査し、経路の表へ振り分ける。どの経路も扱わなければ所有者サービスとして扱う。
ManagedBridgeStatus ManagedServicesBridge::Run(const ManagedServiceInvocation& invocation, const ManagedBridgeRequest& request,
    ManagedServiceResult& result)
{
    Scene& scene = invocation.scene;
    Script& caller = invocation.caller;
    GameObject& target = invocation.target;
    GameObject* related = invocation.related;
    const bool fixedUpdate = invocation.fixedUpdate;
    const bool collisionCallback = invocation.collisionCallback;
    // 対象と関連オブジェクトが、同じシーンの有効なものであることを確かめる。
    if (!target.IsValid() || target.GetScene() != &scene || (related && (!related->IsValid() || related->GetScene() != &scene))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // パケットの解釈の前に扱う転送の経路を試す。
    ManagedServiceArguments arguments;
    const ManagedServiceCall earlyCall{scene, caller, m_impl->view, target, related, request, 0, {}, {}, fixedUpdate};
    if (const RouteResult handled = TryRoutes(PRE_PARSE_ROUTES, *m_impl, BridgeCall{earlyCall, arguments, collisionCallback}, result)) {
        return *handled;
    }
    // 引数を共通の形式へ解釈し、op と selector の組から経路を選ぶ。
    if (!Parse(request, arguments)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const ManagedServiceCall call{scene, caller, m_impl->view, target, related, request, arguments.integer, arguments.values, arguments.text, fixedUpdate};
    const BridgeCall parsed{call, arguments, collisionCallback};
    if (const RouteResult handled = TryRoutes(POST_PARSE_ROUTES, *m_impl, parsed, result)) {
        return *handled;
    }
    // 所有者サービスを呼び出し、出力を確かめてから結果を確定する。
    ManagedServiceResult output;
    ManagedBridgeStatus status = RunOwnerServices(*m_impl, parsed, output);
    if (status == ManagedBridgeStatus::OK) {
        status = ValidateOutput(output, scene);
    }
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
void ManagedServicesBridge::EndCall(uint64_t call)
{
    m_impl->storeTransfers.EndCall(call);
    m_impl->materialTransfers.EndCall(call);
    m_impl->jointTransfers.EndCall(call);
    m_impl->ragdollTransfers.EndCall(call);
    m_impl->renderTransfers.EndCall(call);
    m_impl->assetServices.EndCall(call);
}
ManagedBridgeStatus ManagedServicesBridge::ReadMaterialPacket(Scene& scene, Script& caller, GameObject& target,
    const ManagedBridgeRequest& request, ManagedBridgeReply& reply)
{
    const ManagedServiceBindingScope binding(m_impl->view, scene, target);
    ManagedServiceResult ignored;
    return m_impl->materialTransfers.Run(scene, target, m_impl->view, request, ignored, &reply);
}

ManagedBridgeStatus ManagedServicesBridge::RunJointPacket(const ManagedJointPacketCall& packet, ManagedServiceResult& result)
{
    return m_impl->jointTransfers.Run({packet.scene, packet.target, packet.request, packet.resolver, packet.context, packet.fixed}, result);
}
}
