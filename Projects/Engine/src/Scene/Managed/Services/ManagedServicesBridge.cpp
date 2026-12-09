/// @file    ManagedServicesBridge.cpp
/// @brief   固定値 packet の検証と既存 native ScriptProxy への型付き転送。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include "ManagedServicesBridge.hpp"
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
    } else if (request.op == ManagedBridgeOp::SERVICE_MESH && request.index == SelectorNumber(MeshRendererSelector::APPEND_VERTEX_PAGE)) {
        floatCapacity = MANAGED_MESH_VERTEX_PAGE_FLOAT_CAPACITY;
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

struct ManagedServicesBridge::Impl {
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

ManagedBridgeStatus ManagedServicesBridge::Run(Scene& scene, Script& caller, GameObject& target, GameObject* related,
    const ManagedBridgeRequest& request, ManagedServiceResult& result, bool fixedUpdate, bool collisionCallback)
{
    // 対象と関連オブジェクトが、同じシーンの有効なものであることを確かめる。
    if (!target.IsValid() || target.GetScene() != &scene || (related && (!related->IsValid() || related->GetScene() != &scene))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // op と selector の組から、引数の形式を検査する経路を選ぶ。
    const bool store = request.op == ManagedBridgeOp::SERVICE_SAVE || request.op == ManagedBridgeOp::SERVICE_CONFIG;
    if (request.op == ManagedBridgeOp::SERVICE_ASSETS && request.index >= SelectorNumber(AssetsSelector::SEND_TEXTURE_CHUNK)
        && request.index <= SelectorNumber(AssetsSelector::CANCEL_TEXTURE_UPLOAD)) {
        if (related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return m_impl->assetServices.Run(scene, caller, target, request, 0, {}, {}, result);
    }
    if (request.op == ManagedBridgeOp::SERVICE_MATERIAL && request.index >= 33 && request.index <= 35) {
        if (related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        return m_impl->materialTransfers.Run(scene, target, m_impl->view, request, result);
    }
    // Save と Config は同じ番号を宣言するので、転送の selector は SaveSelector の名前で比べる。
    if (store && request.index >= SelectorNumber(SaveSelector::SEND_TRANSFER_CHUNK) && request.index <= SelectorNumber(SaveSelector::CANCEL_TRANSFER)) {
        if (related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return m_impl->storeTransfers.Run(scene, target, request, result);
    }
    // 引数を共通の形式へ解釈する。
    ManagedServiceArguments arguments;
    if (!Parse(request, arguments)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto& p = arguments.values;
    const auto& t = arguments.text;
    const int64_t integer = arguments.integer;
    // op の範囲ごとに、対応するサービスの実装へ振り分ける。
    if (request.op >= ManagedBridgeOp::SERVICE_LINE && request.op <= ManagedBridgeOp::SERVICE_INSTANCES) {
        if ((arguments.relatedId != 0) != (related != nullptr)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        if (ManagedRagdollTransfers::Handles(request)) {
            if (related) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            return m_impl->ragdollTransfers.Run(scene, target, request, integer, p, t, result, fixedUpdate);
        }
        if (ManagedRenderTransfers::Handles(request)) {
            if (related) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            return m_impl->renderTransfers.Run(scene, target, m_impl->view, request, integer, p, t, result);
        }
        if (request.op <= ManagedBridgeOp::SERVICE_SKINNED_MESH || request.op==ManagedBridgeOp::SERVICE_INSTANCES) {
            return RunRenderComponentServices(scene, m_impl->view, target, related, request, integer, p, t, result);
        }
        return RunComponentServices(scene, m_impl->view, target, related, request, integer, p, t, result, fixedUpdate);
    }
    // Assets のサービスは、関連オブジェクトを取らない専用の経路。
    if (request.op == ManagedBridgeOp::SERVICE_ASSETS || (request.op == ManagedBridgeOp::SERVICE_MATERIAL && request.index == SelectorNumber(MaterialSelector::TRY_SET_RUNTIME_TEXTURE))) {
        if (related || arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return m_impl->assetServices.Run(scene, caller, target, request, integer, p, t, result);
    }
    // Joint の鎖の転送。
    if (request.op == ManagedBridgeOp::SERVICE_JOINT && request.index == SelectorNumber(JointSelector::BEGIN_CHAIN)) {
        if (related || arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return m_impl->jointTransfers.Begin(scene, target, request, integer, p, t, result, fixedUpdate);
    }
    // Joint のその他の操作。
    if (request.op == ManagedBridgeOp::SERVICE_JOINT) {
        if (integer) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        return RunManagedJointService(scene, m_impl->view, target, related, request, p, t, result, fixedUpdate);
    }
    // Render は、呼び出し元自身を対象にした場合だけ受け付ける。
    if (request.op == ManagedBridgeOp::SERVICE_RENDER) {
        if (related || arguments.relatedId || ScriptProxyFor<ScriptSceneProxy>(caller).Self() != &target) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        return RunManagedRenderService(scene, m_impl->view, request, integer, p, t, result);
    }
    // Display も、呼び出し元自身を対象にした場合だけ受け付ける。
    if (request.op == ManagedBridgeOp::SERVICE_DISPLAY) {
        if (related || arguments.relatedId || ScriptProxyFor<ScriptSceneProxy>(caller).Self() != &target) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        return RunManagedDisplayService(scene, m_impl->view, request, integer, p, t, result);
    }
    // Material の値の転送。
    if (request.op == ManagedBridgeOp::SERVICE_MATERIAL && (request.index == 30 || request.index == 32)) {
        if (arguments.relatedId || related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        return m_impl->materialTransfers.Open(scene, target, m_impl->view, request, integer, p, t, result);
    }
    // Save と Config の文字列の転送。
    if (store && (request.index == SelectorNumber(SaveSelector::BEGIN_STRING_TRANSFER) || request.index == SelectorNumber(SaveSelector::BEGIN_DOCUMENT_TRANSFER))) {
        if (arguments.relatedId || related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return m_impl->storeTransfers.Begin(scene, target, request, integer, p, t, result);
    }
    // Material から Config までのサービス。
    if (request.op >= ManagedBridgeOp::SERVICE_MATERIAL && request.op <= ManagedBridgeOp::SERVICE_CONFIG) {
        if (arguments.relatedId || related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        if (request.op == ManagedBridgeOp::SERVICE_MATERIAL) {
            return RunManagedMaterialService(m_impl->view, target, request, integer, p, t, result);
        }
        return RunManagedStoreService(request, integer, p, t, result);
    }
    // Cursor から Scene までのサービス。
    if (request.op >= ManagedBridgeOp::SERVICE_CURSOR && request.op <= ManagedBridgeOp::SERVICE_SCENE) {
        if (arguments.relatedId || related) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (request.op == ManagedBridgeOp::SERVICE_PARTICLE && request.index >= SelectorNumber(ParticleSelector::GET_EMIT_POSITION)) {
            const ManagedServiceBindingScope binding(m_impl->view, scene, target);
            return RunParticleServices(m_impl->view, target, request, integer, p, t, result);
        }
        return m_impl->runtimeServices.Run(scene, caller, target, request, integer, p, t, result);
    }
    // Terrain から Sequence までのサービス。
    if (request.op >= ManagedBridgeOp::SERVICE_TERRAIN && request.op <= ManagedBridgeOp::SERVICE_SEQUENCE) {
        if ((arguments.relatedId != 0) != (related != nullptr)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        return RunWorldFamilyServices(scene, m_impl->view, target, related, request, integer, p, t, result, fixedUpdate);
    }
    // 所有者サービスも予約除去中の row を proxy 経由で読まない。global/2D 操作は row を要求しない。
    uint32_t componentKind = 0;
    switch (request.op) {
    case ManagedBridgeOp::SERVICE_ANIMATOR:
        componentKind = 5;
        break;
    case ManagedBridgeOp::SERVICE_CAMERA:
        componentKind = 8;
        break;
    case ManagedBridgeOp::SERVICE_NAVIGATION:
        componentKind = 9;
        break;
    case ManagedBridgeOp::SERVICE_CHARACTER:
        componentKind = 10;
        break;
    case ManagedBridgeOp::COLLIDER_READ:
    case ManagedBridgeOp::COLLIDER_WRITE:
    case ManagedBridgeOp::COLLIDER_COMMAND:
        if (integer > 0 && integer < 32) {
            componentKind = static_cast<uint32_t>(integer);
        }
        break;
    case ManagedBridgeOp::PHYSICS_BODY_READ_ROTATION:
    case ManagedBridgeOp::PHYSICS_BODY_WRITE_ROTATION:
        componentKind = 1;
        break;
    case ManagedBridgeOp::SERVICE_AUDIO:
        if (IsAudioSourceSelector(request.index)) {
            componentKind = static_cast<uint32_t>(ManagedNativeComponentKind::AUDIO_SOURCE);
        }
        break;
    case ManagedBridgeOp::SERVICE_UI:
        if (IsManagedUiServicePendingRemoval(scene, target, request.index)) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        break;
    default:
        break;
    }
    // 対象の Component が削除予約中なら NOT_FOUND にする。
    if (componentKind && ManagedObjectControls::IsPendingComponentRemoval(target, componentKind)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // op ごとにサービスを呼び出し、結果を output へ集める。
    ManagedServiceResult output;
    if (request.op == ManagedBridgeOp::COLLIDER_READ || request.op == ManagedBridgeOp::COLLIDER_WRITE) {
        // コライダーの読み書きは、引数を検査してから物理サービスへ渡す。
        const bool writing = request.op == ManagedBridgeOp::COLLIDER_WRITE;
        if (request.flags != (writing ? 0u : 1u) || integer < 0 || integer > UINT32_MAX || arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto status = m_impl->physics.RunCollider(target, static_cast<uint32_t>(integer), request.index, writing, p, t, output, fixedUpdate);
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
    } else if (request.op == ManagedBridgeOp::COLLIDER_COMMAND) {
        // コライダーへの命令も、引数を検査してから物理サービスへ渡す。
        if (request.flags || integer < 0 || integer > UINT32_MAX || arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto status = m_impl->physics.RunColliderCommand(target, static_cast<uint32_t>(integer), request.index, p, t, output, fixedUpdate);
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
    } else if (request.op == ManagedBridgeOp::PHYSICS_BODY_READ_ROTATION || request.op == ManagedBridgeOp::PHYSICS_BODY_WRITE_ROTATION) {
        // 物理ボディの回転の読み書きは、引数を検査してから物理サービスへ渡す。
        const bool writing = request.op == ManagedBridgeOp::PHYSICS_BODY_WRITE_ROTATION;
        if (request.flags != (writing ? 0u : 1u) || request.index || integer || arguments.relatedId || !t.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto status = m_impl->physics.RunRotation(target, writing, p, output, fixedUpdate);
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
    } else {
        // それ以外は、サービスの種類ごとの実装へ振り分ける。
        const ManagedServiceBindingScope binding(m_impl->view, scene, target);
        ManagedBridgeStatus status;
        switch (request.op) {
        case ManagedBridgeOp::SERVICE_ANIMATOR:
            status = RunManagedAnimatorService(m_impl->view, target, request, arguments, output);
            break;
        case ManagedBridgeOp::SERVICE_AUDIO:
            status = m_impl->audio.Run(scene, caller, m_impl->view, target, request, arguments, output);
            break;
        case ManagedBridgeOp::SERVICE_UI:
            status = RunManagedUiService(m_impl->view, target, request, arguments, output);
            break;
        case ManagedBridgeOp::SERVICE_CAMERA:
            status = RunManagedCameraService(m_impl->view, target, request, arguments, output);
            break;
        case ManagedBridgeOp::SERVICE_NAVIGATION:
            status = RunManagedNavigationService(m_impl->physics, m_impl->view, target, related, request, arguments,
                output, fixedUpdate);
            break;
        case ManagedBridgeOp::SERVICE_CHARACTER:
            status = RunManagedCharacterService(target, request, arguments, output, fixedUpdate, collisionCallback);
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
    }
    // 出力に非有限値が混ざっていないことと、返すオブジェクトが同じシーンのものであることを確かめてから結果を確定する。
    for (float value : output.values) if (!std::isfinite(value)) return ManagedBridgeStatus::INVALID_ARGUMENT;
    if (output.object && (!output.object->IsValid() || output.object->GetScene() != &scene)) {
        return ManagedBridgeStatus::NOT_FOUND;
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

ManagedBridgeStatus ManagedServicesBridge::RunJointPacket(Scene& scene, GameObject& target, const ManagedBridgeRequest& request,
    ManagedServiceResult& result, ManagedBridgeStatus (*resolver)(void*, uint64_t, GameObject*&), void* context, bool fixed)
{
    return m_impl->jointTransfers.Run(scene, target, request, result, resolver, context, fixed);
}
}
