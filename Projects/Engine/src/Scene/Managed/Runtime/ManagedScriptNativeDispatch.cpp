/// @file    ManagedScriptNativeDispatch.cpp
/// @brief   マネージドからの要求の権限と所属を検証し、ネイティブ側の各サービスへ配送する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "ManagedScriptRuntimeState.hpp"
#include "../Services/Persistence/ManagedDataAssets.hpp"
#include "../Services/ManagedServiceSelectors.hpp"
#include "../Interop/ManagedFieldCodec.hpp"
#include "../Services/Gameplay/ManagedInputBridge.hpp"
#include "../Objects/ManagedObjectControls.hpp"
#include "../Objects/ManagedObjectLifecycle.hpp"
#include "ManagedScriptJobs.hpp"

#include <Engine/Application.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Input/Gamepad.hpp>
#include <Engine/Input/KeyCode.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Components/Physics/WheelColliderComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scripting/ScriptEvent.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include <Engine/Scene/ScriptProxy/Input/ScriptInputProxy.hpp>
#include <Engine/Scene/ScriptProxy/Rendering/ScriptDisplayProxy.hpp>
#include <Engine/Scene/ScriptProxy/Runtime/ScriptTimeProxy.hpp>
#include <Engine/Scene/ScriptProxy/Scene/ScriptSceneProxy.hpp>

namespace fbzz::scene {

namespace {

/// @brief Play の有効なパッド振動要求を、入力フォーカスと寿命を管理する既存の入力系へ渡す。
/// @param[in] request 低域・高域の強さ、実時間の秒数、パッド番号を格納した要求。
/// @param[in] inputProxy この callback の所有者に結び付いた入力窓口。
/// @return 不正な要求、または編集シーンでの呼び出しはモーター出力を変更しない。
ManagedBridgeStatus SetPadVibration(const ManagedBridgeRequest& request, const ScriptInputProxy& inputProxy)
{
    if (!Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (request.integer < -1 || request.integer >= input::Gamepad::MAX_PADS) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto validStrength = [](float value) { return std::isfinite(value) && value >= 0.0f && value <= 1.0f; };
    if (!validStrength(request.x) || !validStrength(request.y)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!std::isfinite(request.z) || request.z < 0.0f) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }

    // 停止だけはゲームの入力フォーカスが外れてもデバイスに届ける。
    const int pad = static_cast<int>(request.integer);
    const bool silent = request.x == 0.0f && request.y == 0.0f;
    if (request.z == 0.0f || silent) {
        inputProxy.StopVibration(pad);
    } else {
        inputProxy.SetVibration(request.x, request.y, request.z, pad);
    }
    return ManagedBridgeStatus::OK;
}

/// @brief 固定長の SERVICE_* パケットではなく、生のバイト列を入力に取る要求の種類。
enum class RawPayloadKind {
    STORE,
    MATERIAL,
    JOINT,
    TEXTURE,
};

/// @brief 生のバイト列を入力に取る (サービス, selector の範囲) と、その入力に課す規則。
/// @note selector 番号は C# の `Invoke(Service, N)` と素の数字で対応する。A5 で contract の selector enum に置き換えるまで、番号はこの表だけに置く。
struct RawPayloadRule {
    ManagedBridgeOp op; ///< 対象のサービス。
    uint32_t firstIndex; ///< 対象の selector の下限 (含む)。
    uint32_t lastIndex; ///< 対象の selector の上限 (含む)。
    RawPayloadKind kind; ///< 生の入力の種類。
    bool rejectsFlags; ///< true のとき flags を 0 以外にした要求を拒否する (読み取り・ページ取得のフラグを受け付けない)。
};

constexpr std::array<RawPayloadRule, 6> RAW_PAYLOAD_RULES = {{
    {ManagedBridgeOp::SERVICE_SAVE, managed_detail::SelectorNumber(managed_detail::SaveSelector::SEND_TRANSFER_CHUNK),
        managed_detail::SelectorNumber(managed_detail::SaveSelector::CANCEL_TRANSFER), RawPayloadKind::STORE, true},
    {ManagedBridgeOp::SERVICE_CONFIG, managed_detail::SelectorNumber(managed_detail::ConfigSelector::SEND_TRANSFER_CHUNK),
        managed_detail::SelectorNumber(managed_detail::ConfigSelector::CANCEL_TRANSFER), RawPayloadKind::STORE, true},
    {ManagedBridgeOp::SERVICE_MATERIAL, 31, 31, RawPayloadKind::MATERIAL, false},
    {ManagedBridgeOp::SERVICE_MATERIAL, 33, 35, RawPayloadKind::MATERIAL, false},
    {ManagedBridgeOp::SERVICE_JOINT, managed_detail::SelectorNumber(managed_detail::JointSelector::SEND_CHAIN_CHUNK),
        managed_detail::SelectorNumber(managed_detail::JointSelector::COMMIT_CHAIN), RawPayloadKind::JOINT, true},
    {ManagedBridgeOp::SERVICE_ASSETS, managed_detail::SelectorNumber(managed_detail::AssetsSelector::SEND_TEXTURE_CHUNK),
        managed_detail::SelectorNumber(managed_detail::AssetsSelector::CANCEL_TEXTURE_UPLOAD), RawPayloadKind::TEXTURE, true},
}};

/// @brief 要求が生のバイト列を入力に取る種類なら、その規則を返す。
/// @param[in] request 検査する要求。op と index だけを見る。
/// @return 該当しなければ nullptr。
const RawPayloadRule* FindRawPayloadRule(const ManagedBridgeRequest& request)
{
    for (const RawPayloadRule& rule : RAW_PAYLOAD_RULES) {
        if (rule.op == request.op && request.index >= rule.firstIndex && request.index <= rule.lastIndex) {
            return &rule;
        }
    }
    return nullptr;
}

/// @brief Material の読み取りパケット (固有の応答形式を持つ) の selector。
constexpr uint32_t MATERIAL_READ_PACKET_INDEX = 31;
/// @brief Display の解像度一覧を問い合わせる selector。
constexpr uint32_t DISPLAY_MODE_QUERY_INDEX = 9;
/// @brief SERVICE_CURSOR のうち、受け取り側の個体へ転送する selector の上限 (0 から含む)。
constexpr uint32_t CURSOR_RECEIVER_MAX_INDEX = 3;
/// @brief Display の snapshot 読み取りを示す flags の上位ビットの位置。
constexpr uint32_t DISPLAY_SNAPSHOT_FLAG_SHIFT = 8;

/// @note Connect はワールドの読み取りと自分が所有する処理の登録を許す。ワールドの変更と同期的な副作用の公開は禁止する。
bool IsConnectionOperation(const ManagedBridgeRequest& request)
{
    switch (request.op) {
    // ワールドの読み取りと、自分が所有する処理の登録・解除。
    case ManagedBridgeOp::OBJECT_IS_ALIVE:
    case ManagedBridgeOp::RESOLVE_GUID:
    case ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE:
    case ManagedBridgeOp::MANAGED_COMPONENTS:
    case ManagedBridgeOp::OBJECT_SELF:
    case ManagedBridgeOp::OBJECT_NAME:
    case ManagedBridgeOp::SCENE_FIND_NAME:
    case ManagedBridgeOp::FIND_CHILD_PATH:
    case ManagedBridgeOp::TRANSFORM_READ:
    case ManagedBridgeOp::TRANSFORM_READ_ROTATION:
    case ManagedBridgeOp::TRANSFORM_READ_SCALE:
    case ManagedBridgeOp::TRANSFORM_READ_DIRECTION:
    case ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS:
    case ManagedBridgeOp::OBJECT_READ:
    case ManagedBridgeOp::COMPONENT_READ:
    case ManagedBridgeOp::SCRIPT_ENABLED_READ:
    case ManagedBridgeOp::SCENE_QUERY:
    case ManagedBridgeOp::SCENE_CAN_CREATE:
    case ManagedBridgeOp::INPUT_KEY:
    case ManagedBridgeOp::INPUT_ACTION:
    case ManagedBridgeOp::INPUT_QUERY:
    case ManagedBridgeOp::PHYSICS_BODY_READ:
    case ManagedBridgeOp::PHYSICS_BODY_READ_ROTATION:
    case ManagedBridgeOp::PHYSICS_WORLD_READ:
    case ManagedBridgeOp::PHYSICS_RAYCAST:
    case ManagedBridgeOp::PHYSICS_SPHERE_CAST:
    case ManagedBridgeOp::PHYSICS_RAYCAST_ALL:
    case ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE:
    case ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED:
    case ManagedBridgeOp::PHYSICS_SPHERE_CAST_FILTERED:
    case ManagedBridgeOp::PHYSICS_RAYCAST_ALL_FILTERED:
    case ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED:
    case ManagedBridgeOp::PHYSICS_WHEEL_CONTACT:
    case ManagedBridgeOp::COLLIDER_READ:
    case ManagedBridgeOp::READ_ASSET:
    case ManagedBridgeOp::REGISTER_DELAY:
    case ManagedBridgeOp::REGISTER_TWEEN:
    case ManagedBridgeOp::CANCEL_JOB:
    case ManagedBridgeOp::CANCEL_OWNER:
    case ManagedBridgeOp::SUBSCRIBE_EVENT:
    case ManagedBridgeOp::UNSUBSCRIBE_EVENT:
        return true;
    // サービス呼び出しは内部モードの要求だけを許す。
    case ManagedBridgeOp::SERVICE_ANIMATOR:
    case ManagedBridgeOp::SERVICE_AUDIO:
    case ManagedBridgeOp::SERVICE_UI:
    case ManagedBridgeOp::SERVICE_CAMERA:
    case ManagedBridgeOp::SERVICE_NAVIGATION:
    case ManagedBridgeOp::SERVICE_CHARACTER:
    case ManagedBridgeOp::SERVICE_APPLICATION:
    case ManagedBridgeOp::SERVICE_LIGHT:
    case ManagedBridgeOp::SERVICE_PARTICLE:
    case ManagedBridgeOp::SERVICE_SCENE:
    case ManagedBridgeOp::SERVICE_MATERIAL:
    case ManagedBridgeOp::SERVICE_SAVE:
    case ManagedBridgeOp::SERVICE_CONFIG:
    case ManagedBridgeOp::SERVICE_TERRAIN:
    case ManagedBridgeOp::SERVICE_WATER:
    case ManagedBridgeOp::SERVICE_VFX:
    case ManagedBridgeOp::SERVICE_SEQUENCE:
    case ManagedBridgeOp::SERVICE_RENDER:
    case ManagedBridgeOp::SERVICE_DISPLAY:
    case ManagedBridgeOp::SERVICE_JOINT:
    case ManagedBridgeOp::SERVICE_ASSETS:
    case ManagedBridgeOp::SERVICE_LINE:
    case ManagedBridgeOp::SERVICE_SPRITE:
    case ManagedBridgeOp::SERVICE_SORTING_GROUP:
    case ManagedBridgeOp::SERVICE_TRAIL:
    case ManagedBridgeOp::SERVICE_MESH_TRAIL:
    case ManagedBridgeOp::SERVICE_MESH:
    case ManagedBridgeOp::SERVICE_SKINNED_MESH:
    case ManagedBridgeOp::SERVICE_MOTION_WARP:
    case ManagedBridgeOp::SERVICE_IK:
    case ManagedBridgeOp::SERVICE_RAGDOLL:
    case ManagedBridgeOp::SERVICE_SPRING_BONE:
    case ManagedBridgeOp::SERVICE_UI_ANIMATOR:
    case ManagedBridgeOp::SERVICE_PATROL:
    case ManagedBridgeOp::SERVICE_SPLINE_FOLLOWER:
    case ManagedBridgeOp::SERVICE_CAMERA_SHAKE:
    case ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA:
    case ManagedBridgeOp::SERVICE_AUDIO_MIXER_SEND:
    case ManagedBridgeOp::SERVICE_FLOW_FIELD:
    case ManagedBridgeOp::SERVICE_INSTANCES:
        return (request.flags & kManagedInternalMode) != 0;
    // Cursor は index 0 の要求なら内部モードでなくても許す。
    case ManagedBridgeOp::SERVICE_CURSOR:
        return (request.flags & kManagedInternalMode) != 0 || request.index == 0;
    default:
        return false;
    }
}

/// @note 描画候補の scope は world 読み取りだけに限定し、CLR Script 取得や予約・通知を認めない。
bool IsDrawOperation(const ManagedBridgeRequest& request)
{
    // 描画中は、CLR オブジェクトの取得や描画外のサービスを拒否する。
    switch (request.op) {
    case ManagedBridgeOp::MANAGED_COMPONENTS:
    case ManagedBridgeOp::SCRIPT_ENABLED_READ:
    case ManagedBridgeOp::READ_ASSET:
    case ManagedBridgeOp::SERVICE_SAVE:
    case ManagedBridgeOp::SERVICE_CONFIG:
    case ManagedBridgeOp::SERVICE_DISPLAY:
    case ManagedBridgeOp::SERVICE_JOINT:
    case ManagedBridgeOp::SERVICE_ASSETS:
        return false;
    default:
        break;
    }

    if (request.op == ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE && request.index == UINT32_MAX) {
        return false;
    }
    if (request.op >= ManagedBridgeOp::REGISTER_DELAY && request.op <= ManagedBridgeOp::PUBLISH_EVENT) {
        return false;
    }

    // 描画でも利用できるサービスは、読み取りモードの要求だけを通す。
    if (request.op >= ManagedBridgeOp::SERVICE_ANIMATOR && request.op <= ManagedBridgeOp::SERVICE_RENDER) {
        return (request.flags & kManagedInternalMode) != 0;
    }
    if (request.op >= ManagedBridgeOp::SERVICE_LINE && request.op <= ManagedBridgeOp::SERVICE_INSTANCES) {
        return (request.flags & kManagedInternalMode) != 0;
    }
    return IsConnectionOperation(request);
}

}

int32_t __cdecl ManagedScriptRuntime::NativeDispatch(const ManagedBridgeRequest* request, ManagedBridgeReply* reply)
{
    // 応答先が有効な場合だけ状態コードを応答に書き込める。
    if (!request) {
        return static_cast<int32_t>(ManagedBridgeStatus::INVALID_ARGUMENT);
    }
    if (!reply) {
        return static_cast<int32_t>(ManagedBridgeStatus::INVALID_ARGUMENT);
    }

    // 応答を初期化し、状態コードの書き込みと出力バッファへの転送を行う補助ラムダを用意する。
    *reply = {};
    const auto finish = [&](ManagedBridgeStatus status) {
        reply->status = status;
        return static_cast<int32_t>(status);
    };
    auto& runtime = Instance();
    auto& impl = *runtime.m_impl;

    // サービスへ渡す前にパケットの版と入力領域を検査する。
    if (request->abiVersion != kManagedBridgeAbiVersion) {
        return finish(ManagedBridgeStatus::ABI_MISMATCH);
    }
    if (request->inputBytes && !request->input) {
        return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
    }
    if (request->op == ManagedBridgeOp::DIAGNOSTIC) {
        const std::string text(request->input ? request->input : "", request->inputBytes);
        FBZZ_LOG_ERROR("Managed Script: %s", text.c_str());
        return finish(ManagedBridgeStatus::OK);
    }

    const auto output = [&](std::string_view text) {
        if (text.size() > (std::numeric_limits<uint32_t>::max)()) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }

        // 容量不足でも応答には必要なバイト数を載せ、呼び出し側が取り直せるようにする。
        reply->outputBytes = static_cast<uint32_t>(text.size());
        if (text.size() > request->outputCapacity) {
            return finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        if (text.empty()) {
            return finish(ManagedBridgeStatus::OK);
        }
        if (!request->output) {
            return finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }

        std::memcpy(request->output, text.data(), text.size());
        return finish(ManagedBridgeStatus::OK);
    };
    // GUID 文字列からオブジェクト参照を解決し、Managed 側のハンドルを応答に詰める。
    const auto resolveGuid = [&](ManagedScriptAdapter& ownerAdapter) {
        ScriptObjectReference reference;
        reference.guid.assign(request->input ? request->input : "", request->inputBytes);
        if (!runtime.ResolveReference(ownerAdapter, reference)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (reference.id.IsValid()) {
            GameObject* object = ownerAdapter.m_scene->GetGameObject(reference.id);
            reply->integer = std::bit_cast<int64_t>(impl.instances.RegisterObject(*ownerAdapter.m_scene, *object));
            reply->callId = ownerAdapter.m_scene->GetRenderSceneGeneration();
        }
        reply->valueKind = ManagedValueKind::GAME_OBJECT;
        return output(reference.guid);
    };
    // 保存 ID を持つ有効なスクリプトが対象に付いているかを照会する。
    const auto hasScriptEntry = [&](GameObject* target) {
        // 保存 ID による照会だけを受け付ける。入力は終端を含まないバイト列。
        const bool isSavedScriptQuery = request->flags == 2 && request->index == UINT32_MAX;
        if (!isSavedScriptQuery) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (request->inputBytes == 0 || request->inputBytes > 128) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (target && !target->GetScene()) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }

        const std::string_view savedId(request->input, request->inputBytes);
        if (savedId.find('\0') != std::string_view::npos) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }

        reply->integer = 0;
        if (!target) {
            return finish(ManagedBridgeStatus::OK);
        }
        const auto* component = target->GetComponent<ScriptComponent>();
        if (!component) {
            return finish(ManagedBridgeStatus::OK);
        }
        for (const auto& entry : component->scripts) {
            if (!entry.m_pendingRemoval && entry.savedScriptId == savedId) {
                reply->integer = 1;
                break;
            }
        }
        return finish(ManagedBridgeStatus::OK);
    };
    // GUID と保存 ID の組から、スクリプトまたは内蔵コンポーネントの参照を解決する。
    const auto resolveComponent = [&](ManagedScriptAdapter& ownerAdapter) {
        if (!ownerAdapter.HasLiveContext() || request->flags) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }

        // 空でない GUID と保存 ID 欄を改行一つで区切る。内蔵コンポーネント参照では保存 ID 欄を空にする。
        const std::string_view input(request->input ? request->input : "", request->inputBytes);
        const size_t separator = input.find('\n');
        if (separator == std::string_view::npos || separator == 0) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (input.find('\n', separator + 1) != std::string_view::npos) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (input.find('\0') != std::string_view::npos) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view guid = input.substr(0, separator);
        const std::string_view savedId = input.substr(separator + 1);

        // 同じ GUID が複数ある場合は、誤った個体へ参照を結び付けないように拒否する。
        GameObject* target = nullptr;
        for (auto& object : ownerAdapter.m_scene->GameObjects()) {
            if (object.instanceId != guid) {
                continue;
            }
            if (target) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            target = &object;
        }
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }

        // スクリプト参照には保存 ID と生成時の識別子、内蔵コンポーネント参照には登録の寿命識別子を返す。
        uint64_t lifetime = 0;
        std::string referenceBirth;
        if (request->index == UINT32_MAX) {
            if (!ScriptFactory::IsValidSavedScriptId(savedId)) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            auto* scripts = target->GetComponent<ScriptComponent>();
            if (!scripts) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }

            ManagedScriptAdapter* resolved = nullptr;
            for (auto& entry : scripts->scripts) {
                if (entry.m_pendingRemoval || entry.savedScriptId != savedId) {
                    continue;
                }
                if (resolved) {
                    return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
                }
                resolved = runtime.FindAdapter(entry.script.get());
            }
            if (!resolved) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            reply->instanceId = resolved->InstanceId();
            referenceBirth = resolved->m_referenceBirth;
        } else {
            if (!savedId.empty()) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            if (managed_detail::ManagedObjectControls::IsPendingComponentRemoval(*target, request->index)) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            bool exists = false;
            const auto status = managed_detail::ManagedObjectControls::Component(*target, request->index, ManagedBridgeOp::COMPONENT_READ, exists, &lifetime);
            if (status != ManagedBridgeStatus::OK) {
                return finish(status);
            }
            if (!exists || (request->index != 0 && !lifetime)) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
        }

        const uint64_t objectId = impl.instances.RegisterObject(*ownerAdapter.m_scene, *target);
        if (request->index == 0) {
            lifetime = objectId;
        }
        reply->integer = std::bit_cast<int64_t>(objectId);
        reply->callId = ownerAdapter.m_scene->GetRenderSceneGeneration();
        reply->generation = lifetime;
        return output(request->index == UINT32_MAX ? std::string(guid) + '\n' + referenceBirth : std::string(guid));
    };

    // 初期化中は通常のコールバック ID がまだないため、準備中のアダプターへ照会を届ける。
    ManagedScriptAdapter* preparingAdapter = impl.instances.preparation;
    if (!preparingAdapter && !impl.instances.settingsPreparation.empty()) {
        // 準備中のアダプターを、設定の準備中の一覧から探す。
        const auto found = std::find_if(impl.instances.settingsPreparation.begin(), impl.instances.settingsPreparation.end(), [&](const ManagedScriptAdapter* adapter) {
            return request->generation == adapter->Generation() && request->instanceId == adapter->InstanceId() && request->ownerId == adapter->OwnerId();
        });
        if (found != impl.instances.settingsPreparation.end()) {
            preparingAdapter = *found;
        }
    }
    const bool isPreparationQuery = request->op == ManagedBridgeOp::RESOLVE_GUID
        || request->op == ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE
        || request->op == ManagedBridgeOp::OBJECT_IS_ALIVE
        || request->op == ManagedBridgeOp::COMPONENT_READ;
    if (isPreparationQuery && preparingAdapter) {
        // 準備中の呼び出しは、所有者の世代が一致することを確かめる。
        auto& preparing = *preparingAdapter;
        if (std::this_thread::get_id() != impl.loader.mainThread || request->callId) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        const bool matchesPreparationOwner = request->generation == preparing.Generation()
            && request->instanceId == preparing.InstanceId() && request->ownerId == preparing.OwnerId();
        if (!matchesPreparationOwner) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if (request->op == ManagedBridgeOp::RESOLVE_GUID) {
            return resolveGuid(preparing);
        }
        // 準備中のコンポーネント参照を解決する。
        if (request->op == ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE) {
            return resolveComponent(preparing);
        }
        if (request->op == ManagedBridgeOp::COMPONENT_READ) {
            GameObject* target = preparing.HasLiveContext()
                ? impl.instances.ResolveObject(*preparing.m_scene, std::bit_cast<uint64_t>(request->integer)) : nullptr;
            if (request->flags == 2) {
                return hasScriptEntry(target);
            }
            if (request->flags > 1 || request->index == UINT32_MAX || request->inputBytes) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            if (!request->flags && std::bit_cast<uint64_t>(request->integer) != preparing.m_objectId) {
                return finish(ManagedBridgeStatus::INVALID_SCOPE);
            }
            if (!target) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            bool exists = false;
            uint64_t lifetime = 0;
            const auto status = managed_detail::ManagedObjectControls::Component(*target, request->index,
                ManagedBridgeOp::COMPONENT_READ, exists, request->flags ? &lifetime : nullptr);
            if (request->index == 0 && exists) {
                lifetime = std::bit_cast<uint64_t>(request->integer);
            }
            if (request->flags) {
                reply->integer = std::bit_cast<int64_t>(lifetime);
            } else {
                reply->integer = exists ? 1 : 0;
            }
            return finish(status);
        }
        reply->valueKind = ManagedValueKind::BOOL;
        reply->integer = preparing.HasLiveContext()
            && impl.instances.ResolveObject(*preparing.m_scene, std::bit_cast<uint64_t>(request->integer)) ? 1 : 0;
        return finish(ManagedBridgeStatus::OK);
    }

    // 通常の要求は、実行中のコールバックのスレッド・世代・所有者に結び付ける。
    const auto& scope = impl.calls.scope;
    if (std::this_thread::get_id() != impl.loader.mainThread) {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }
    if (!scope.callId || request->callId != scope.callId) {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }
    const bool matchesScopeOwner = request->generation == scope.generation
        && request->instanceId == scope.instanceId
        && request->ownerId == scope.ownerId;
    if (!matchesScopeOwner) {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }

    const std::string_view policy = ManagedCallbackPolicy(scope.callback);
    if (policy == "no_engine_api") {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }
    if (policy == "subscription_only" && !IsConnectionOperation(*request)) {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }
    if (policy == "draw_readonly" && !IsDrawOperation(*request)) {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }
    // 呼び出しの所有者を引き当て、世代と実行コンテキストが生きていることを確かめる。
    const auto owner = impl.instances.adapters.find(request->ownerId);
    if (owner == impl.instances.adapters.end()) {
        return finish(ManagedBridgeStatus::NOT_FOUND);
    }
    auto& adapter = *owner->second;
    if (adapter.m_generation != request->generation || adapter.m_instanceId != request->instanceId) {
        return finish(ManagedBridgeStatus::STALE_GENERATION);
    }
    if (!adapter.HasLiveContext()) {
        return finish(ManagedBridgeStatus::NOT_FOUND);
    }
    if (adapter.Generation() != impl.loader.generation) {
        return finish(ManagedBridgeStatus::STALE_GENERATION);
    }
    Scene& scene = *adapter.m_scene;
    // コンポーネント参照の解決と、遅延・Tween・イベントの登録を、対象の解決より先に処理する。
    if (request->op == ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE) {
        return resolveComponent(adapter);
    }
    if (request->op >= ManagedBridgeOp::REGISTER_DELAY && request->op <= ManagedBridgeOp::PUBLISH_EVENT) {
        if (!Script::IsInPlayMode()) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        const std::string_view input(request->input ? request->input : "", request->inputBytes);
        if (request->op == ManagedBridgeOp::PUBLISH_EVENT) {
            return finish(managed_detail::PublishManagedEvent(input));
        }
        size_t offset = 0;
        uint64_t receiverId = 0;
        if (!managed_detail::Read(input, offset, receiverId)
            || (request->op != ManagedBridgeOp::SUBSCRIBE_EVENT && input.size() != 8)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        ManagedScriptAdapter* receiver = nullptr;
        for (const auto& [id, candidate] : impl.instances.adapters)
            if (candidate->InstanceId() == receiverId && candidate->Generation() == impl.loader.generation && candidate->HasLiveContext() && candidate->m_scene == &scene) {
                receiver = candidate;
                break;
            }
        if (!receiver) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        const uint64_t token = std::bit_cast<uint64_t>(request->integer);
        switch (request->op) {
        case ManagedBridgeOp::REGISTER_DELAY:
        case ManagedBridgeOp::REGISTER_TWEEN:
            if (!ScriptProxyFor<ScriptSceneProxy>(receiver).IsActiveAndEnabled()) {
                return finish(ManagedBridgeStatus::INVALID_SCOPE);
            }
            return finish(managed_detail::RegisterManagedJob(*receiver, *request));
        case ManagedBridgeOp::SUBSCRIBE_EVENT:
            if (!ScriptProxyFor<ScriptSceneProxy>(receiver).IsActiveAndEnabled() || request->flags || request->index) {
                return finish(ManagedBridgeStatus::INVALID_SCOPE);
            }
            return finish(managed_detail::SubscribeManagedEvent(*receiver, token, input.substr(offset)));
        case ManagedBridgeOp::CANCEL_JOB:
        case ManagedBridgeOp::UNSUBSCRIBE_EVENT:
            if (!token || request->flags || request->index) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            managed_detail::CancelManagedJob(*receiver, token);
            return finish(ManagedBridgeStatus::OK);
        case ManagedBridgeOp::CANCEL_OWNER:
            if (token || request->flags || request->index) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            managed_detail::CancelManagedOwner(*receiver);
            return finish(ManagedBridgeStatus::OK);
        default:
            return finish(ManagedBridgeStatus::UNSUPPORTED);
        }
    }
    // アセットの読み取り要求を処理する。
    if (request->op == ManagedBridgeOp::READ_ASSET) {
        if (request->flags == 1) {
            if (request->integer || request->index || request->reserved0 || request->reserved1 || impl.calls.assetReadIdsExhausted || impl.calls.assetReads.size() >= 32) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            std::string json;
            const auto status = managed_detail::ReadDataAsset(std::string_view(request->input ? request->input : "", request->inputBytes), json);
            if (status != ManagedBridgeStatus::OK) {
                return finish(status);
            }
            const uint64_t token = impl.calls.nextAssetRead;
            if (token == UINT64_MAX) {
                impl.calls.assetReadIdsExhausted = true;
            } else ++impl.calls.nextAssetRead;
            reply->integer = std::bit_cast<int64_t>(token);
            reply->generation = json.size();
            impl.calls.assetReads.emplace(token, ManagedCallScope::AssetRead{scope, scene.GetRenderSceneGeneration(), adapter.m_objectId, std::move(json)});
            return finish(ManagedBridgeStatus::OK);
        }
        const uint64_t token = std::bit_cast<uint64_t>(request->integer);
        const auto found = impl.calls.assetReads.find(token);
        if (found == impl.calls.assetReads.end()) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        const auto& captured = found->second;
        if (captured.caller.generation != scope.generation || captured.caller.instanceId != scope.instanceId || captured.caller.ownerId != scope.ownerId
            || captured.caller.callId != scope.callId || captured.sceneLifetime != scene.GetRenderSceneGeneration() || captured.objectId != adapter.m_objectId) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if (request->flags == 3) {
            impl.calls.assetReads.erase(found);
            return finish(ManagedBridgeStatus::OK);
        }
        if (request->flags != 2 || request->inputBytes || request->index > 65536) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const uint64_t offset = static_cast<uint64_t>(request->reserved0) | (static_cast<uint64_t>(request->reserved1) << 32);
        if (offset > captured.bytes.size()) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const size_t count = std::min<size_t>(request->index, captured.bytes.size() - static_cast<size_t>(offset));
        reply->generation = captured.bytes.size();
        reply->integer = std::bit_cast<int64_t>(offset + count);
        reply->flags = offset + count == captured.bytes.size() ? 1U : 0U;
        return output(std::string_view(captured.bytes).substr(static_cast<size_t>(offset), count));
    }
    // Play モード専用の要求は、編集中なら INVALID_SCOPE で拒否する。
    const bool lifecycle = request->op == ManagedBridgeOp::SCENE_CREATE || request->op == ManagedBridgeOp::SCENE_INSTANTIATE
        || request->op == ManagedBridgeOp::OBJECT_DESTROY || request->op == ManagedBridgeOp::SCENE_CAN_CREATE
        || request->op == ManagedBridgeOp::OBJECTS_DESTROY;
    const bool physics = request->op >= ManagedBridgeOp::PHYSICS_BODY_READ && request->op <= ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE
        && request->op != ManagedBridgeOp::OBJECTS_DESTROY;
    if ((lifecycle || physics) && !Script::IsInPlayMode()) {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }
    if ((request->op == ManagedBridgeOp::COMPONENT_ADD || request->op == ManagedBridgeOp::COMPONENT_REMOVE
        || request->op == ManagedBridgeOp::SCENE_SPAWN_MANY) && !Script::IsInPlayMode()) {
        return finish(ManagedBridgeStatus::INVALID_SCOPE);
    }
    // 複数オブジェクトの一括要求のうち、バッチ転送の経路に載る形式のものを処理する。
    if ((request->op == ManagedBridgeOp::OBJECTS_DESTROY || request->op == ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS
        || request->op == ManagedBridgeOp::OBJECTS_SET_WORLD_POSITIONS || request->op == ManagedBridgeOp::OBJECTS_TRANSLATE_WORLD) && request->flags >> 8) {
        struct ResolutionContext {
            Impl& impl;
            Scene& scene;
        } context{impl, scene};
        const auto resolve = [](void* state, uint64_t token, GameObject*& object) {
            auto& context = *static_cast<ResolutionContext*>(state);
            const auto found = context.impl.instances.objects.Find(token);
            if (found && found->scene != &context.scene) {
                return ManagedBridgeStatus::SCENE_MISMATCH;
            }
            object = context.impl.instances.ResolveObject(context.scene, token);
            return ManagedBridgeStatus::OK;
        };
        return finish(impl.bridges.batchTransfers.Run(scene, *request, *reply, impl.bridges.transformBatch, resolve, &context));
    }
    if (request->op == ManagedBridgeOp::OBJECTS_DESTROY) {
        if (request->flags || !std::isfinite(request->x) || request->x < 0.0f) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const uint64_t referenceBytes = static_cast<uint64_t>(request->index) * kManagedBatchReferenceBytes;
        if (request->inputBytes != referenceBytes) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }

        // 全対象が同じシーンに属することを確かめてから、一括破棄を依頼する。
        std::vector<GameObject*> targets;
        targets.reserve(request->index);
        const std::string_view input(request->input ? request->input : "", request->inputBytes);
        size_t offset = 0;
        for (uint32_t index = 0; index < request->index; ++index) {
            uint64_t token = 0;
            uint64_t lifetime = 0;
            if (!managed_detail::Read(input, offset, token) || !managed_detail::Read(input, offset, lifetime)
                || (token != 0 && lifetime == 0)) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            if (lifetime && lifetime != scene.GetRenderSceneGeneration()) {
                return finish(ManagedBridgeStatus::SCENE_MISMATCH);
            }
            const auto found = impl.instances.objects.Find(token);
            if (found && found->scene != &scene) {
                return finish(ManagedBridgeStatus::SCENE_MISMATCH);
            }
            targets.push_back(token ? impl.instances.ResolveObject(scene, token) : nullptr);
        }
        return finish(managed_detail::ManagedObjectLifecycle::DestroyMany(scene, targets, request->x, reply->index, reply->flags));
    }
    // 複数オブジェクトのワールド座標の一括読み書きを処理する。
    if (request->op == ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS
        || request->op == ManagedBridgeOp::OBJECTS_SET_WORLD_POSITIONS
        || request->op == ManagedBridgeOp::OBJECTS_TRANSLATE_WORLD) {
        struct ResolutionContext {
            Impl& impl;
            Scene& scene;
        } context{impl, scene};
        const auto resolve = [](void* state, uint64_t token, GameObject*& object) {
            auto& context = *static_cast<ResolutionContext*>(state);
            const auto found = context.impl.instances.objects.Find(token);
            if (found && found->scene != &context.scene) {
                return ManagedBridgeStatus::SCENE_MISMATCH;
            }
            object = context.impl.instances.ResolveObject(context.scene, token);
            return ManagedBridgeStatus::OK;
        };
        return finish(impl.bridges.transformBatch.Run(scene, *request, *reply, resolve, &context));
    }
    // Display の snapshot 読み取りを処理する。
    if (request->op == ManagedBridgeOp::SERVICE_DISPLAY && request->flags >> DISPLAY_SNAPSHOT_FLAG_SHIFT) {
        return finish(impl.bridges.batchTransfers.ReadSnapshot(scene, *request, *reply));
    }
    // AI の群衆の更新と姿勢の転送を処理する。
    if (request->op == ManagedBridgeOp::AI_CROWD_STEP) {
        if (!Script::IsInPlayMode()) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if (request->index == 0) {
            return finish(impl.bridges.aiCrowdTransfer.Run(*request, *reply));
        }
        if (request->index != 1) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        struct ResolutionContext {
            Impl& impl;
            Scene& scene;
        } context{impl, scene};
        const auto resolve = [](void* state, uint64_t token, GameObject*& object) {
            auto& context = *static_cast<ResolutionContext*>(state);
            const auto found = context.impl.instances.objects.Find(token);
            if (found && found->scene != &context.scene) {
                return ManagedBridgeStatus::SCENE_MISMATCH;
            }
            object = context.impl.instances.ResolveObject(context.scene, token);
            return ManagedBridgeStatus::OK;
        };
        return finish(impl.bridges.aiPoseTransfer.Run(scene, *request, *reply, resolve, &context));
    }
    // ここから先は、トークンから対象のオブジェクトを解決して処理する。
    GameObject* target = impl.instances.ResolveObject(scene, std::bit_cast<uint64_t>(request->integer));
    // 画面解像度の一覧の照会は、自分自身を対象にした固定形式の要求だけを受け付ける。
    if (request->op == ManagedBridgeOp::SERVICE_DISPLAY && request->index == DISPLAY_MODE_QUERY_INDEX) {
        constexpr size_t DISPLAY_MODE_QUERY_BYTES = 24;
        if (request->flags != 1 || !target || target != adapter.m_gameObject) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (request->inputBytes != DISPLAY_MODE_QUERY_BYTES || !request->input) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (std::any_of(request->input, request->input + DISPLAY_MODE_QUERY_BYTES, [](char value) { return value != 0; })) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (!core::Application::Get().GetWindowWidth()) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        const auto modes = ScriptProxyFor<ScriptDisplayProxy>(adapter).EnumResolutions();
        if (modes.size() > UINT32_MAX) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::string bytes;
        managed_detail::Append(bytes, static_cast<uint32_t>(modes.size()));
        for (const auto& mode : modes) {
            managed_detail::Append(bytes, mode.width);
            managed_detail::Append(bytes, mode.height);
        }
        reply->index = static_cast<uint32_t>(modes.size());
        reply->callId = scene.GetRenderSceneGeneration();
        if (bytes.size() > request->outputCapacity || !request->output) {
            const auto captured = impl.bridges.batchTransfers.OpenRead(scene, *request, std::move(bytes), static_cast<uint32_t>(modes.size()), *reply);
            return finish(captured == ManagedBridgeStatus::OK ? ManagedBridgeStatus::BUFFER_TOO_SMALL : captured);
        }
        return output(bytes);
    }
    // 解決したオブジェクトを応答に詰める補助ラムダ。
    const auto objectReply = [&](GameObject& object) {
        reply->valueKind = ManagedValueKind::GAME_OBJECT;
        reply->integer = std::bit_cast<int64_t>(impl.instances.RegisterObject(scene, object));
        reply->callId = scene.GetRenderSceneGeneration();
        return output(object.instanceId);
    };
    // 物理ボディ・Collider・各サービスの呼び出しは、パケットを検査してサービスへ渡し、結果を応答へ書き出す。
    if ((request->op >= ManagedBridgeOp::COLLIDER_READ && request->op <= ManagedBridgeOp::PHYSICS_BODY_WRITE_ROTATION)
        || (request->op >= ManagedBridgeOp::SERVICE_ANIMATOR && request->op <= ManagedBridgeOp::SERVICE_ASSETS)
        || (request->op >= ManagedBridgeOp::SERVICE_LINE && request->op <= ManagedBridgeOp::SERVICE_INSTANCES)) {
        if (!Script::IsInPlayMode() && request->op <= ManagedBridgeOp::SERVICE_CHARACTER) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        const bool paged = request->flags == 257U;
        const RawPayloadRule* rawRule = FindRawPayloadRule(*request);
        const bool usesRawPayload = rawRule != nullptr;
        const bool rawRejectsFlags = rawRule && rawRule->rejectsFlags;
        const bool jointRaw = rawRule && rawRule->kind == RawPayloadKind::JOINT;
        // 独自パケットのうち変更専用の要求は、読み取りやページ取得のフラグを受け付けない。
        if (!paged && request->flags > 1) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (rawRejectsFlags && request->flags) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }

        // 入力の最小サイズと、ページ取得の応答バッファを検査する。
        constexpr uint32_t MIN_RAW_PAYLOAD_BYTES = 8;
        constexpr uint32_t MIN_SERVICE_PAYLOAD_BYTES = 24;
        constexpr uint32_t MAX_PAGE_BYTES = 1048576;
        const uint32_t minInputBytes = usesRawPayload ? MIN_RAW_PAYLOAD_BYTES : MIN_SERVICE_PAYLOAD_BYTES;
        if (request->inputBytes < minInputBytes) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (paged && (!request->output || !request->outputCapacity || request->outputCapacity > MAX_PAGE_BYTES)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        // 変更要求には固定最大応答を先に要求し、成功した変更を容量不足で再送しない。
        if (!(request->flags & 1U) && (!request->output || request->outputCapacity < 1024)) {
            reply->outputBytes = 1024;
            return finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        if (request->op == ManagedBridgeOp::SERVICE_MATERIAL && request->index == MATERIAL_READ_PACKET_INDEX) {
            return finish(impl.bridges.servicesBridge.ReadMaterialPacket(scene, adapter, *target, *request, *reply));
        }
        // 入力の形式を検査して、関連オブジェクトを解決する。
        size_t offset = 0;
        uint64_t relatedId = 0;
        if (!usesRawPayload && !managed_detail::Read(std::string_view(request->input, request->inputBytes), offset, relatedId)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const auto found = impl.instances.objects.Find(relatedId);
        if (found && found->scene != &scene) {
            return finish(ManagedBridgeStatus::SCENE_MISMATCH);
        }
        GameObject* related = relatedId ? impl.instances.ResolveObject(scene, relatedId) : nullptr;
        if (relatedId && !related) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        managed_detail::ManagedServiceResult result;
        // 呼び出しを組み立て、所有者のアダプターを決めてサービスを実行する。
        auto serviceRequest = *request;
        if (paged) {
            serviceRequest.flags = 1;
        }
        ManagedScriptAdapter* serviceOwner = &adapter;
        if (request->op == ManagedBridgeOp::SERVICE_CURSOR && request->index <= CURSOR_RECEIVER_MAX_INDEX) {
            uint64_t receiverOwner = 0;
            if (!managed_detail::ManagedServicesBridge::CursorOwner(serviceRequest, receiverOwner)) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            const auto receiver = impl.instances.adapters.find(receiverOwner);
            if (receiver == impl.instances.adapters.end() || receiver->second->Generation() != impl.loader.generation
                || !receiver->second->HasLiveContext() || receiver->second->m_scene != &scene || receiver->second->m_gameObject != target) {
                return finish(ManagedBridgeStatus::INVALID_SCOPE);
            }
            serviceOwner = receiver->second;
            if (request->index == 0 && (serviceOwner->IsRuntimeFaulted() || serviceOwner->RequirementsBlocked()
                || !ScriptProxyFor<ScriptSceneProxy>(serviceOwner).IsActiveAndEnabled())) {
                return finish(ManagedBridgeStatus::INVALID_SCOPE);
            }
            serviceRequest.ownerId = receiverOwner;
        }
        ManagedBridgeStatus status;
        if (jointRaw) {
            struct ResolveContext {
                Impl& impl;
                Scene& scene;
            } context{impl, scene};
            const auto resolve = [](void* state, uint64_t token, GameObject*& object) {
                auto& context = *static_cast<ResolveContext*>(state);
                const auto found = context.impl.instances.objects.Find(token);
                if (found && found->scene != &context.scene) {
                    return ManagedBridgeStatus::SCENE_MISMATCH;
                }
                object = context.impl.instances.ResolveObject(context.scene, token);
                return ManagedBridgeStatus::OK;
            };
            status = impl.bridges.servicesBridge.RunJointPacket(scene, *target, *request, result, resolve, &context, scope.callback == ManagedCallback::FIXED_UPDATE);
        } else status = impl.bridges.servicesBridge.Run(scene, *serviceOwner, *target, related, serviceRequest, result,
            scope.callback == ManagedCallback::FIXED_UPDATE, scope.callback >= ManagedCallback::COLLISION_ENTER && scope.callback <= ManagedCallback::TRIGGER_EXIT);
        if (status != ManagedBridgeStatus::OK) {
            return finish(status);
        }
        const bool blend = request->op == ManagedBridgeOp::SERVICE_ANIMATOR
            && request->index == managed_detail::SelectorNumber(managed_detail::AnimatorSelector::GET_CURRENT_BLEND_WEIGHTS);
        // 結果を呼び出し側の形式 (値・文字列・オブジェクトの ID・GUID) に並べるための大きさを求める。
        const size_t valueCount = blend ? result.blendWeights.size() : result.values.size();
        const size_t textCount = blend ? result.blendWeights.size() : result.text.size() + (result.hasBorrowedText ? 1U : 0U);
        if (valueCount > UINT32_MAX || textCount > UINT32_MAX) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (result.object && (result.object->GetScene() != &scene || scene.GetGameObject(result.object->GetID()) != result.object)) {
            return finish(ManagedBridgeStatus::SCENE_MISMATCH);
        }
        const std::string_view guid = result.object ? std::string_view(result.object->instanceId) : std::string_view{};
        const auto textAt = [&](size_t index) -> std::string_view {
            return blend ? std::string_view(result.blendWeights[index].first) : index == result.text.size() && result.hasBorrowedText ? result.borrowedText : std::string_view(result.text[index]);
        };
        uint64_t total = 20 + static_cast<uint64_t>(valueCount) * 4 + guid.size();
        for (size_t index = 0; index < textCount; ++index) {
            const auto text = textAt(index);
            if (text.size() > UINT32_MAX || UINT64_MAX - total < text.size() + 4) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            total += text.size() + 4;
        }
        // ページ取得なら要求された範囲、そうでなければ全体を書き出す範囲を決める。
        const uint64_t start = paged ? (static_cast<uint64_t>(request->reserved1) << 32) | request->reserved0 : 0;
        if (start > total) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (!paged && (total > request->outputCapacity || (total && !request->output))) {
            reply->outputBytes = total > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(total);
            return finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        uint64_t cursor = 0;
        uint32_t written = 0;
        // 必要範囲だけを caller buffer へ転送し、全応答 byte string を一時生成しない。
        const auto append = [&](const char* data, size_t length) {
            const uint64_t end = cursor + length;
            if (end > start && written < request->outputCapacity) {
                const size_t skip = start > cursor ? static_cast<size_t>(start - cursor) : 0;
                const size_t bytes = std::min(length - skip, static_cast<size_t>(request->outputCapacity - written));
                if (bytes) {
                    std::memcpy(request->output + written, data + skip, bytes);
                }
                written += static_cast<uint32_t>(bytes);
            }
            cursor = end;
        };
        const auto scalar = [&]<typename T>(const T& value) { append(std::bit_cast<const char*>(&value), sizeof(value)); };
        scalar(static_cast<uint32_t>(valueCount));
        scalar(static_cast<uint32_t>(textCount));
        for (size_t index = 0; index < valueCount; ++index) {
            scalar(blend ? result.blendWeights[index].second : result.values[index]);
        }
        for (size_t index = 0; index < textCount; ++index) {
            const auto text = textAt(index);
            scalar(static_cast<uint32_t>(text.size()));
            append(text.data(), text.size());
        }
        scalar(result.object ? impl.instances.RegisterObject(scene, *result.object) : uint64_t{0});
        scalar(static_cast<uint32_t>(guid.size()));
        append(guid.data(), guid.size());
        reply->integer = result.integer;
        reply->callId = scene.GetRenderSceneGeneration();
        reply->outputBytes = written;
        if (paged) {
            reply->generation = total;
            reply->flags = start + written == total ? 1U : 0U;
        }
        return finish(ManagedBridgeStatus::OK);
    }
    // ここから先は、操作の種類ごとに個別の処理を行う。
    switch (request->op) {
    // オブジェクトの所有・読み書き・親子付け。
    case ManagedBridgeOp::OBJECTS_OWN: {
        if (!Script::IsInPlayMode() || request->flags
            || request->inputBytes != static_cast<uint64_t>(request->index) * 16U) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        // 呼び出し元のアダプターを探し、渡されたオブジェクトのトークンを検査して、所有するオブジェクトの表へ登録する。
        ManagedScriptAdapter* receiver = nullptr;
        for (const auto& [id, candidate] : impl.instances.adapters)
            if (candidate->InstanceId() == std::bit_cast<uint64_t>(request->integer) && candidate->Generation() == impl.loader.generation && candidate->HasLiveContext() && candidate->m_scene == &scene) {
                receiver = candidate;
                break;
            }
        if (!receiver) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        std::vector<EntityID> entities;
        const auto previous = impl.instances.ownedObjects.find(receiver->OwnerId());
        if (previous != impl.instances.ownedObjects.end() && previous->second.scene == &scene && previous->second.lifetime == scene.GetRenderSceneGeneration())
            for (EntityID entity : previous->second.entities) if (scene.GetGameObject(entity)) entities.push_back(entity);
        size_t offset = 0;
        const std::string_view bytes(request->input ? request->input : "", request->inputBytes);
        for (uint32_t index = 0; index < request->index; ++index) {
            uint64_t token = 0, lifetime = 0;
            if (!managed_detail::Read(bytes, offset, token) || !managed_detail::Read(bytes, offset, lifetime)
                || lifetime != scene.GetRenderSceneGeneration()) {
                return finish(ManagedBridgeStatus::SCENE_MISMATCH);
            }
            GameObject* object = impl.instances.ResolveObject(scene, token);
            if (!object) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            if (std::find(entities.begin(), entities.end(), object->GetID()) == entities.end()) {
                entities.push_back(object->GetID());
            }
        }
        impl.instances.ownedObjects.insert_or_assign(receiver->OwnerId(), ManagedInstanceTable::OwnedObjects{&scene, scene.GetRenderSceneGeneration(), std::move(entities)});
        return finish(ManagedBridgeStatus::OK);
    }
    case ManagedBridgeOp::OBJECT_READ: {
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        if (request->index == 5) {
            GameObject* parent = target->GetParent();
            return parent ? objectReply(*parent) : finish(ManagedBridgeStatus::NOT_FOUND);
        }
        std::string text;
        const auto status = managed_detail::ManagedObjectControls::Read(*target, request->index, *reply, text);
        return status == ManagedBridgeStatus::OK ? output(text) : finish(status);
    }
    case ManagedBridgeOp::OBJECT_WRITE: {
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        if (request->flags) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view bytes(request->input ? request->input : "", request->inputBytes);
        size_t offset = 0;
        int64_t value = 0;
        if (!managed_detail::Read(bytes, offset, value)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        return finish(managed_detail::ManagedObjectControls::Write(*target, request->index, value, bytes.substr(offset)));
    }
    case ManagedBridgeOp::OBJECT_SET_PARENT: {
        if (!target || request->flags || request->index || request->inputBytes != 8) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        size_t offset = 0;
        uint64_t token = 0;
        const std::string_view bytes(request->input, request->inputBytes);
        if (!managed_detail::Read(bytes, offset, token)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const auto found = impl.instances.objects.Find(token);
        if (found && found->scene != &scene) {
            return finish(ManagedBridgeStatus::SCENE_MISMATCH);
        }
        GameObject* parent = token ? impl.instances.ResolveObject(scene, token) : nullptr;
        if (token && !parent) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        reply->integer = managed_detail::ManagedObjectControls::SetParent(*target, parent) ? 1 : 0;
        return finish(ManagedBridgeStatus::OK);
    }
    // コンポーネントの読み取り・追加・削除。
    case ManagedBridgeOp::COMPONENT_READ:
    case ManagedBridgeOp::COMPONENT_ADD:
    case ManagedBridgeOp::COMPONENT_REMOVE: {
        // 保存 ID によるスクリプトの有無の照会。
        if (request->op == ManagedBridgeOp::COMPONENT_READ && request->flags == 2) {
            return hasScriptEntry(target);
        }
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        // 内蔵コンポーネントは、存在と寿命を確かめて応答へ載せる。
        if (request->index != UINT32_MAX) {
            if (request->flags > (request->op == ManagedBridgeOp::COMPONENT_READ ? 1U : 0U) || request->inputBytes) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            bool exists = false;
            uint64_t lifetime = 0;
            const auto status = managed_detail::ManagedObjectControls::Component(*target, request->index, request->op, exists,
                request->flags ? &lifetime : nullptr);
            if (request->index == 0 && exists) {
                lifetime = std::bit_cast<uint64_t>(request->integer);
            }
            reply->integer = request->flags ? std::bit_cast<int64_t>(lifetime) : (exists ? 1 : 0);
            if (status == ManagedBridgeStatus::INVALID_ARGUMENT && request->op == ManagedBridgeOp::COMPONENT_ADD
                && managed_detail::ManagedObjectControls::IsPendingComponentRemoval(*target, request->index)) {
                output("The Component is pending removal; wait until Cleanup completes before adding this type.");
                return finish(status);
            }
            return finish(status);
        }
        // COMPONENT_ADD: スクリプトを作って対象へ追加する。
        if (request->op == ManagedBridgeOp::COMPONENT_ADD) {
            const std::string_view source(request->input ? request->input : "", request->inputBytes);
            std::string type;
            if (!ScriptFactory::ResolveTypeName(source, type)) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            ScriptEntry entry;
            std::unique_ptr<Script> created = ScriptFactory::Create(type, entry.savedScriptId);
            auto* managed = runtime.FindAdapter(created.get());
            if (!managed) {
                return finish(ManagedBridgeStatus::LOAD_FAILED);
            }
            created->SetContext(&scene, target);
            if (!runtime.BindOwner(*managed)) {
                return finish(ManagedBridgeStatus::LOAD_FAILED);
            }
            const uint64_t instance = managed->InstanceId();
            auto* component = target->GetComponent<ScriptComponent>();
            if (!component) {
                component = &target->AddComponent<ScriptComponent>();
            }
            entry.script = std::move(created);
            component->scripts.push_back(std::move(entry));
            reply->integer = std::bit_cast<int64_t>(instance);
            return finish(ManagedBridgeStatus::OK);
        }
        // COMPONENT_REMOVE: 8 バイトの識別子で指定した要素を取り除く。
        if (request->op != ManagedBridgeOp::COMPONENT_REMOVE || request->inputBytes != 8) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        uint64_t instance = 0;
        size_t offset = 0;
        if (!managed_detail::Read(std::string_view(request->input, request->inputBytes), offset, instance)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (auto* component = target->GetComponent<ScriptComponent>())
            for (ScriptEntry& entry : component->scripts) {
                auto* managed = runtime.FindAdapter(entry.script.get());
                if (!managed || managed->InstanceId() != instance || managed->Generation() != impl.loader.generation) {
                    continue;
                }
                entry.m_pendingRemoval = true;
                managed->enabled = false;
                runtime.CancelOwned(*managed);
                reply->integer = 1;
                return finish(ManagedBridgeStatus::OK);
            }
        reply->integer = 0;
        return finish(ManagedBridgeStatus::OK);
    }
    // スクリプトの有効状態。
    case ManagedBridgeOp::SCRIPT_ENABLED_READ:
    case ManagedBridgeOp::SCRIPT_ENABLED_WRITE: {
        if (request->flags > 1 || request->index || request->inputBytes) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        for (const auto& [id, candidate] : impl.instances.adapters) {
            if (candidate->InstanceId() != std::bit_cast<uint64_t>(request->integer) || candidate->Generation() != impl.loader.generation) {
                continue;
            }
            if (!candidate->HasLiveContext() || candidate->m_scene != &scene) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            auto* component = candidate->m_gameObject->GetComponent<ScriptComponent>();
            if (!component) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            for (ScriptEntry& entry : component->scripts) {
                if (entry.script.get() != candidate) {
                    continue;
                }
                if (request->op == ManagedBridgeOp::SCRIPT_ENABLED_WRITE) {
                    if (entry.m_pendingRemoval) {
                        return finish(ManagedBridgeStatus::NOT_FOUND);
                    }
                    candidate->enabled = request->flags != 0;
                    if (!candidate->enabled) {
                        runtime.CancelOwned(*candidate);
                    }
                }
                reply->integer = candidate->enabled && !entry.m_pendingRemoval ? 1 : 0;
                return finish(ManagedBridgeStatus::OK);
            }
        }
        return finish(ManagedBridgeStatus::NOT_FOUND);
    }
    // シーンの問い合わせ・オブジェクトの生成と破棄。
    case ManagedBridgeOp::SCENE_QUERY:
    case ManagedBridgeOp::SCENE_SPAWN_MANY: {
        const std::string_view bytes(request->input ? request->input : "", request->inputBytes);
        size_t offset = 0;
        // 入力から文字列を 1 つ取り出す補助。長さが範囲を超えれば失敗にする。
        const auto text = [&](std::string_view& value) {
            uint32_t length = 0;
            if (!managed_detail::Read(bytes, offset, length) || length > bytes.size() - offset) {
                return false;
            }
            value = bytes.substr(offset, length);
            offset += length;
            return value.find('\0') == std::string_view::npos;
        };
        std::vector<GameObject*> objects;
        // SCENE_QUERY: 名前・タグ・部品の条件に合うオブジェクトを探す。
        if (request->op == ManagedBridgeOp::SCENE_QUERY) {
            std::string_view name, tag, part;
            if (request->flags > 1 || !text(name) || !text(tag) || !text(part) || offset != bytes.size()) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            const auto status = managed_detail::ManagedObjectControls::Query(scene, target, request->index, name, tag, part, request->flags != 0, objects);
            if (status != ManagedBridgeStatus::OK) {
                return finish(status);
            }
        } else {
            if (request->flags > 1 || request->integer) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            // SCENE_SPAWN_MANY: 同じ参照から複数のオブジェクトを生成する。
            const uint64_t required = 4ULL + static_cast<uint64_t>(request->index) * 76U;
            if (required > UINT32_MAX) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            const uint32_t capacity = static_cast<uint32_t>(required);
            if (request->outputCapacity < capacity || !request->output) {
                reply->outputBytes = capacity;
                return finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
            }
            std::string_view reference;
            if (!text(reference) || bytes.size() - offset != static_cast<size_t>(request->index) * 28U) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            std::vector<managed_detail::ManagedObjectLifecycle::SpawnPose> poses(request->index);
            for (auto& pose : poses)
                for (float* value : {&pose.position.x, &pose.position.y, &pose.position.z, &pose.rotation.x, &pose.rotation.y, &pose.rotation.z, &pose.rotation.w})
                    if (!managed_detail::Read(bytes, offset, *value)) {
                        return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
                    }
            const auto status = managed_detail::ManagedObjectLifecycle::SpawnMany(scene, reference, request->flags != 0, poses, objects);
            if (status != ManagedBridgeStatus::OK) {
                return finish(status);
            }
        }
        // 見つけた (または生成した) オブジェクトを、トークンと GUID の並びへ符号化して返す。
        std::string encoded;
        managed_detail::Append(encoded, static_cast<uint32_t>(objects.size()));
        for (GameObject* object : objects) {
            if (object->instanceId.size() > 64) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            managed_detail::Append(encoded, impl.instances.RegisterObject(scene, *object));
            managed_detail::Append(encoded, static_cast<uint32_t>(object->instanceId.size()));
            encoded.append(object->instanceId);
        }
        reply->index = static_cast<uint32_t>(objects.size());
        reply->callId = scene.GetRenderSceneGeneration();
        return output(encoded);
    }
    case ManagedBridgeOp::SCENE_CREATE:
    case ManagedBridgeOp::SCENE_INSTANTIATE: {
        if (request->flags > 1 || request->index || request->integer) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        // 変更要求は再送しない。GUID の最大長より大きい出力を生成前に確保させる。
        if (!request->output || request->outputCapacity < 64) {
            reply->outputBytes = 64;
            return finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        std::string_view input(request->input ? request->input : "", request->inputBytes);
        math::Vector3 position{request->x, request->y, request->z};
        math::Quaternion rotation = math::Quaternion::Identity();
        if (request->flags) {
            size_t offset = 0;
            if (!managed_detail::Read(input, offset, rotation.x) || !managed_detail::Read(input, offset, rotation.y)
                || !managed_detail::Read(input, offset, rotation.z) || !managed_detail::Read(input, offset, rotation.w)) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            input.remove_prefix(offset);
        }
        GameObject* created = nullptr;
        const auto status = request->op == ManagedBridgeOp::SCENE_CREATE
            ? managed_detail::ManagedObjectLifecycle::Create(scene, input, created, request->flags ? &position : nullptr, request->flags ? &rotation : nullptr)
            : managed_detail::ManagedObjectLifecycle::Instantiate(scene, input, created, request->flags ? &position : nullptr, request->flags ? &rotation : nullptr);
        return status == ManagedBridgeStatus::OK && created ? objectReply(*created) : finish(status);
    }
    case ManagedBridgeOp::SCENE_CAN_CREATE:
        if (request->flags || request->inputBytes || request->integer) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        reply->valueKind = ManagedValueKind::BOOL;
        reply->integer = scene.CanCreateGameObjects(request->index) ? 1 : 0;
        break;
    case ManagedBridgeOp::OBJECT_DESTROY:
        if (request->flags || request->index || request->inputBytes) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return finish(managed_detail::ManagedObjectLifecycle::Destroy(scene, *target, request->x));
    // 物理ボディの読み書きと、ワールド・レイキャスト・オーバーラップの問い合わせ。
    case ManagedBridgeOp::PHYSICS_BODY_READ:
    case ManagedBridgeOp::PHYSICS_BODY_WRITE:
    case ManagedBridgeOp::PHYSICS_BODY_COMMAND:
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return finish(impl.bridges.physicsBridge.RunBody(*target, *request, *reply, scope.callback == ManagedCallback::FIXED_UPDATE));
    case ManagedBridgeOp::PHYSICS_WORLD_READ:
        if (!Script::GetPhysicsWorld()) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return finish(impl.bridges.physicsBridge.RunWorld(*Script::GetPhysicsWorld(), *request, *reply));
    case ManagedBridgeOp::PHYSICS_RAYCAST:
    case ManagedBridgeOp::PHYSICS_SPHERE_CAST:
    case ManagedBridgeOp::PHYSICS_RAYCAST_ALL:
    case ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE:
    case ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED:
    case ManagedBridgeOp::PHYSICS_SPHERE_CAST_FILTERED:
    case ManagedBridgeOp::PHYSICS_RAYCAST_ALL_FILTERED:
    case ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED:
    case ManagedBridgeOp::PHYSICS_WHEEL_CONTACT: {
        if (!Script::IsInPlayMode()) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        const bool wheelContact = request->op == ManagedBridgeOp::PHYSICS_WHEEL_CONTACT;
        if (request->flags >> 8) {
            return finish(impl.bridges.batchTransfers.ReadSnapshot(scene, *request, *reply));
        }
        if (!Script::GetPhysicsWorld()) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        constexpr uint32_t DIRECTION_BYTES = 3 * sizeof(float);
        constexpr uint32_t FILTER_HEADER_BYTES = 2 * sizeof(uint32_t);
        ManagedBridgeRequest query = *request;
        bool skipWheelContact = false;
        if (wheelContact) {
            // 車輪の寿命を検証してから、共通フィルター付きレイに車輪の寸法を渡す。
            constexpr uint32_t FILTERED_RAY_BYTES = DIRECTION_BYTES + FILTER_HEADER_BYTES + sizeof(uint64_t);
            constexpr uint32_t WHEEL_KIND = static_cast<uint32_t>(ManagedNativeComponentKind::WHEEL_COLLIDER);
            if (request->flags || request->index || request->inputBytes != FILTERED_RAY_BYTES + sizeof(uint64_t)) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            if (!target || managed_detail::ManagedObjectControls::IsPendingComponentRemoval(*target, WHEEL_KIND)) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            const auto* wheel = target->GetComponent<WheelColliderComponent>();
            if (!wheel) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            uint64_t lifetime = 0;
            std::memcpy(&lifetime, request->input + FILTERED_RAY_BYTES, sizeof(lifetime));
            if (!lifetime || lifetime != scene.GetComponentLifetime<WheelColliderComponent>(target->GetID())) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            skipWheelContact = !target->activeInHierarchy() || !wheel->enabled || !wheel->HasValidDimensions();
            query.op = ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED;
            query.inputBytes = FILTERED_RAY_BYTES;
            query.w = skipWheelContact ? 0.0f : wheel->ContactDistance();
        }

        GameObject* ignored = nullptr;
        if (query.op >= ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED && query.op <= ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED) {
            // 向きと半径の直後から、レイヤー、トリガー、除外オブジェクトを読む。
            uint32_t optionsOffset = DIRECTION_BYTES;
            if (query.op == ManagedBridgeOp::PHYSICS_SPHERE_CAST_FILTERED) {
                optionsOffset += sizeof(float);
            } else if (query.op == ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED) {
                optionsOffset = 0;
            }
            if (query.inputBytes != optionsOffset + FILTER_HEADER_BYTES + sizeof(uint64_t)) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            size_t ignoredIdOffset = optionsOffset + FILTER_HEADER_BYTES;
            uint64_t token = 0;
            if (!managed_detail::Read(std::string_view(query.input, query.inputBytes), ignoredIdOffset, token)) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            const auto found = impl.instances.objects.Find(token);
            if (found && found->scene != &scene) {
                return finish(ManagedBridgeStatus::SCENE_MISMATCH);
            }
            ignored = token ? impl.instances.ResolveObject(scene, token) : nullptr;
            if (token && !ignored) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
        }
        std::vector<managed_detail::ManagedPhysicsHit> hits;
        if (!skipWheelContact) {
            const auto status = impl.bridges.physicsBridge.Query(scene, *Script::GetPhysicsWorld(), query, hits, ignored);
            if (status != ManagedBridgeStatus::OK) {
                return finish(status);
            }
        }
        if (hits.size() > UINT32_MAX) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::string bytes;
        managed_detail::Append(bytes, static_cast<uint32_t>(hits.size()));
        for (const auto& hit : hits) {
            if (!hit.object) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            managed_detail::Append(bytes, impl.instances.RegisterObject(scene, *hit.object));
            if (request->op != ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE && request->op != ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED) {
                for (float value : {hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance}) {
                    managed_detail::Append(bytes, value);
                }
            }
            managed_detail::Append(bytes, static_cast<uint32_t>(hit.object->instanceId.size()));
            bytes.append(hit.object->instanceId);
        }
        reply->index = static_cast<uint32_t>(hits.size());
        reply->callId = scene.GetRenderSceneGeneration();
        if (bytes.size() > request->outputCapacity || (!bytes.empty() && !request->output)) {
            const auto captured = impl.bridges.batchTransfers.OpenRead(scene, *request, std::move(bytes), static_cast<uint32_t>(hits.size()), *reply);
            return finish(captured == ManagedBridgeStatus::OK ? ManagedBridgeStatus::BUFFER_TOO_SMALL : captured);
        }
        return output(bytes);
    }
    // オブジェクトの解決・名前・階層パスの検索。
    case ManagedBridgeOp::RESOLVE_GUID:
        return resolveGuid(adapter);
    case ManagedBridgeOp::OBJECT_IS_ALIVE:
        reply->valueKind = ManagedValueKind::BOOL;
        reply->integer = target ? 1 : 0;
        break;
    case ManagedBridgeOp::OBJECT_SELF:
        return objectReply(*adapter.m_gameObject);
    case ManagedBridgeOp::OBJECT_NAME:
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return output(target->name);
    case ManagedBridgeOp::SCENE_FIND_NAME: {
        const std::string_view name(request->input ? request->input : "", request->inputBytes);
        if (name.empty() || request->flags > 1) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        GameObject* match = nullptr;
        for (GameObject& object : scene.GameObjects()) {
            if (object.name != name || (!(request->flags & 1U) && !object.activeInHierarchy())) {
                continue;
            }
            if (match) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            match = &object;
        }
        return match ? objectReply(*match) : finish(ManagedBridgeStatus::NOT_FOUND);
    }
    case ManagedBridgeOp::FIND_CHILD_PATH: {
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        if (request->flags > 1) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view bytes(request->input ? request->input : "", request->inputBytes);
        size_t offset = 0;
        uint32_t count = 0;
        if (!managed_detail::Read(bytes, offset, count) || count == 0) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        // 各パス要素には、長さのフィールドと空でない名前が必要になる。
        constexpr size_t MIN_PATH_SEGMENT_BYTES = sizeof(uint32_t) + 1;
        if (count > (bytes.size() - offset) / MIN_PATH_SEGMENT_BYTES) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        for (uint32_t index = 0; index < count; ++index) {
            uint32_t length = 0;
            if (!managed_detail::Read(bytes, offset, length) || !length || length > bytes.size() - offset) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            const std::string_view name = bytes.substr(offset, length);
            offset += length;
            GameObject* match = nullptr;
            for (int childIndex = 0; childIndex < target->GetChildCount(); ++childIndex) {
                GameObject* child = target->GetChild(childIndex);
                if (!child || child->name != name || (!(request->flags & 1U) && !child->activeInHierarchy())) {
                    continue;
                }
                if (match) {
                    return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
                }
                match = child;
            }
            if (!match) {
                return finish(ManagedBridgeStatus::NOT_FOUND);
            }
            target = match;
        }
        if (offset != bytes.size()) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        return objectReply(*target);
    }
    // Managed コンポーネントの一覧。
    case ManagedBridgeOp::MANAGED_COMPONENTS: {
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        if (request->flags == 1) {
            if (request->inputBytes || !request->output || request->outputCapacity < 8 || request->outputCapacity > 1048576) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            auto* component = target->GetComponent<ScriptComponent>();
            const size_t size = component ? component->scripts.size() : 0;
            if (request->index > size) {
                return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            size_t cursor = request->index;
            uint32_t count = 0;
            const uint32_t capacity = request->outputCapacity / 8;
            while (cursor < size && count < capacity) {
                auto& entry = component->scripts[cursor++];
                ManagedScriptAdapter* item = runtime.FindAdapter(entry.script.get());
                if (!item || item->Generation() != impl.loader.generation || entry.m_pendingRemoval) {
                    continue;
                }
                if (item->m_scene != &scene || item->m_gameObject != target) {
                    item->SetContext(&scene, target);
                }
                if (!item->HasLiveContext() && !runtime.BindOwner(*item)) {
                    continue;
                }
                if (!item->HasLiveContext()) {
                    continue;
                }
                const uint64_t instance = item->InstanceId();
                std::memcpy(request->output + count * 8, &instance, 8);
                ++count;
            }
            reply->index = count;
            reply->integer = static_cast<int64_t>(cursor);
            reply->flags = cursor == size ? 1U : 0U;
            reply->outputBytes = count * 8;
            return finish(ManagedBridgeStatus::OK);
        }
        if (request->flags || request->index || request->inputBytes) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::vector<uint64_t> instances;
        if (auto* component = target->GetComponent<ScriptComponent>()) {
            for (auto& entry : component->scripts) {
                ManagedScriptAdapter* item = runtime.FindAdapter(entry.script.get());
                if (!item || item->Generation() != impl.loader.generation || entry.m_pendingRemoval) {
                    continue;
                }
                // inactive/未 Awake の個体も取得できる。所属の接続だけを確定し、callback と保存参照の再解決は行わない。
                if (item->m_scene != &scene || item->m_gameObject != target) {
                    item->SetContext(&scene, target);
                }
                if (!item->HasLiveContext() && !runtime.BindOwner(*item)) {
                    continue;
                }
                if (item->HasLiveContext()) {
                    instances.push_back(item->InstanceId());
                }
            }
        }
        std::string bytes;
        managed_detail::Append(bytes, static_cast<uint32_t>(instances.size()));
        for (uint64_t instance : instances) {
            managed_detail::Append(bytes, instance);
        }
        reply->index = static_cast<uint32_t>(instances.size());
        return output(bytes);
    }
    // Transform の読み書き。
    case ManagedBridgeOp::TRANSFORM_READ: {
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        if (request->index > static_cast<uint32_t>(ManagedTransformValue::WORLD_POSITION)) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const auto position = request->index == static_cast<uint32_t>(ManagedTransformValue::LOCAL_POSITION)
            ? target->transform.position : target->transform.worldPosition;
        reply->valueKind = ManagedValueKind::VECTOR3;
        reply->x = position.x;
        reply->y = position.y;
        reply->z = position.z;
        break;
    }
    case ManagedBridgeOp::TRANSFORM_READ_ROTATION:
    case ManagedBridgeOp::TRANSFORM_WRITE_LOCAL_ROTATION:
    case ManagedBridgeOp::TRANSFORM_WRITE_WORLD_ROTATION:
    case ManagedBridgeOp::TRANSFORM_READ_SCALE:
    case ManagedBridgeOp::TRANSFORM_WRITE_LOCAL_SCALE:
    case ManagedBridgeOp::TRANSFORM_READ_DIRECTION:
    case ManagedBridgeOp::TRANSFORM_ROTATE:
    case ManagedBridgeOp::TRANSFORM_LOOK_AT:
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return finish(impl.bridges.transformBatch.RunPose(*target, *request, *reply));
    case ManagedBridgeOp::TRANSFORM_WRITE_LOCAL:
    case ManagedBridgeOp::TRANSFORM_WRITE_WORLD:
    case ManagedBridgeOp::TRANSFORM_TRANSLATE_LOCAL: {
        if (!target) {
            return finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return finish(impl.bridges.transformBatch.RunPosition(*target, *request));
    }
    // 時間と入力。
    case ManagedBridgeOp::TIME: {
        // 時間の問い合わせは、コールバックの種類に応じて固定刻みかフレーム刻みの時間を返す。
        const bool isContactCallback = scope.callback >= ManagedCallback::COLLISION_ENTER
            && scope.callback <= ManagedCallback::TRIGGER_EXIT;
        const bool usesFixedTime = scope.callback == ManagedCallback::FIXED_UPDATE || isContactCallback;
        const bool usesFrameTime = scope.callback == ManagedCallback::UPDATE || scope.callback == ManagedCallback::LATE_UPDATE;
        if (!usesFixedTime && !usesFrameTime) {
            return finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        reply->valueKind = ManagedValueKind::FLOAT;
        reply->x = usesFixedTime ? ScriptProxyFor<ScriptTimeProxy>(adapter).FixedDeltaTime() : ScriptProxyFor<ScriptTimeProxy>(adapter).DeltaTime();
        break;
    }
    case ManagedBridgeOp::INPUT_KEY: {
        if (request->index > static_cast<uint32_t>(ManagedInputValue::UP) || request->integer < 0 || request->integer > 255) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        // キー入力の問い合わせ。
        const auto key = static_cast<input::KeyCode>(request->integer);
        reply->valueKind = ManagedValueKind::BOOL;
        reply->integer = request->index == static_cast<uint32_t>(ManagedInputValue::HELD) ? ScriptProxyFor<ScriptInputProxy>(adapter).GetKey(key)
            : request->index == static_cast<uint32_t>(ManagedInputValue::DOWN) ? ScriptProxyFor<ScriptInputProxy>(adapter).GetKeyDown(key) : ScriptProxyFor<ScriptInputProxy>(adapter).GetKeyUp(key);
        break;
    }
    case ManagedBridgeOp::INPUT_VIBRATION:
        return finish(SetPadVibration(*request, ScriptProxyFor<ScriptInputProxy>(adapter)));
    case ManagedBridgeOp::INPUT_ACTION: {
        // 入力アクションの問い合わせ。
        if (request->flags) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view action(request->input ? request->input : "", request->inputBytes);
        const auto status = managed_detail::ManagedInputBridge::Read(action, request->index, *reply);
        if (status == ManagedBridgeStatus::NOT_FOUND) {
            impl.diagnostic = "Unknown input " + std::string(request->index == static_cast<uint32_t>(ManagedInputValue::AXIS) ? "axis" : "button")
                + " '" + std::string(action) + "'.";
        }
        return finish(status);
    }
    case ManagedBridgeOp::INPUT_QUERY: {
        if (request->flags >> 8) {
            return finish(impl.bridges.batchTransfers.ReadSnapshot(scene, *request, *reply));
        }
        // 入力を名前で問い合わせる。
        if (request->flags > 1 || (request->flags == 1 && (request->index < static_cast<uint32_t>(ManagedInputQuery::BUTTON_NAMES)
            || request->index > static_cast<uint32_t>(ManagedInputQuery::AXIS_NAMES) || request->inputBytes))) {
            return finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view name(request->input ? request->input : "", request->inputBytes);
        std::string names;
        const auto status = managed_detail::ManagedInputBridge::Query(name, request->index, *reply, names);
        if (status != ManagedBridgeStatus::OK) {
            return finish(status);
        }
        if (request->flags == 1) {
            reply->callId = scene.GetRenderSceneGeneration();
            if (names.size() <= request->outputCapacity) {
                return output(names);
            }
            const auto opened = impl.bridges.batchTransfers.OpenRead(scene, *request, std::move(names), reply->index, *reply);
            return finish(opened == ManagedBridgeStatus::OK ? ManagedBridgeStatus::BUFFER_TOO_SMALL : opened);
        }
        return names.empty() ? finish(status) : output(names);
    }
    default:
        return finish(ManagedBridgeStatus::UNSUPPORTED);
    }
    return finish(ManagedBridgeStatus::OK);
}

}
