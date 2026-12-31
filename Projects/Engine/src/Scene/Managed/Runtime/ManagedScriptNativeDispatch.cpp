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
    MESH,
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

constexpr std::array<RawPayloadRule, 7> RAW_PAYLOAD_RULES = {{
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
    {ManagedBridgeOp::SERVICE_MESH, managed_detail::SelectorNumber(managed_detail::MeshRendererSelector::REPLACE_GEOMETRY),
        managed_detail::SelectorNumber(managed_detail::MeshRendererSelector::UPDATE_VERTICES), RawPayloadKind::MESH, true},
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

/// @brief Connect でも許す操作。ワールドの読み取りと、自分が所有する処理の登録・解除。
constexpr std::array CONNECTION_OPERATIONS = {
    ManagedBridgeOp::OBJECT_IS_ALIVE, ManagedBridgeOp::RESOLVE_GUID, ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE,
    ManagedBridgeOp::MANAGED_COMPONENTS, ManagedBridgeOp::OBJECT_SELF, ManagedBridgeOp::OBJECT_NAME, ManagedBridgeOp::SCENE_FIND_NAME,
    ManagedBridgeOp::FIND_CHILD_PATH, ManagedBridgeOp::TRANSFORM_READ, ManagedBridgeOp::TRANSFORM_READ_ROTATION,
    ManagedBridgeOp::TRANSFORM_READ_SCALE, ManagedBridgeOp::TRANSFORM_READ_DIRECTION, ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS,
    ManagedBridgeOp::OBJECT_READ, ManagedBridgeOp::COMPONENT_READ, ManagedBridgeOp::SCRIPT_ENABLED_READ, ManagedBridgeOp::SCENE_QUERY,
    ManagedBridgeOp::SCENE_CAN_CREATE, ManagedBridgeOp::INPUT_KEY, ManagedBridgeOp::INPUT_ACTION, ManagedBridgeOp::INPUT_QUERY,
    ManagedBridgeOp::PHYSICS_BODY_READ, ManagedBridgeOp::PHYSICS_BODY_READ_ROTATION, ManagedBridgeOp::PHYSICS_WORLD_READ,
    ManagedBridgeOp::PHYSICS_RAYCAST, ManagedBridgeOp::PHYSICS_SPHERE_CAST, ManagedBridgeOp::PHYSICS_RAYCAST_ALL,
    ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE, ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED, ManagedBridgeOp::PHYSICS_SPHERE_CAST_FILTERED,
    ManagedBridgeOp::PHYSICS_RAYCAST_ALL_FILTERED, ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED, ManagedBridgeOp::PHYSICS_WHEEL_CONTACT,
    ManagedBridgeOp::COLLIDER_READ, ManagedBridgeOp::READ_ASSET, ManagedBridgeOp::REGISTER_DELAY, ManagedBridgeOp::REGISTER_TWEEN,
    ManagedBridgeOp::CANCEL_JOB, ManagedBridgeOp::CANCEL_OWNER, ManagedBridgeOp::SUBSCRIBE_EVENT, ManagedBridgeOp::UNSUBSCRIBE_EVENT,
};

/// @brief SERVICE_* の操作か。番号が 2 つの連続した範囲に分かれている。
constexpr bool IsServiceOperation(ManagedBridgeOp op)
{
    return (op >= ManagedBridgeOp::SERVICE_ANIMATOR && op <= ManagedBridgeOp::SERVICE_ASSETS)
        || (op >= ManagedBridgeOp::SERVICE_LINE && op <= ManagedBridgeOp::SERVICE_INSTANCES);
}

/// @note Connect はワールドの読み取りと自分が所有する処理の登録を許す。ワールドの変更と同期的な副作用の公開は禁止する。
bool IsConnectionOperation(const ManagedBridgeRequest& request)
{
    // Cursor は index 0 の要求なら内部モードでなくても許す。
    if (request.op == ManagedBridgeOp::SERVICE_CURSOR) {
        return (request.flags & kManagedInternalMode) != 0 || request.index == 0;
    }
    // サービス呼び出しは内部モードの要求だけを許す。
    if (IsServiceOperation(request.op)) {
        return (request.flags & kManagedInternalMode) != 0;
    }
    return std::find(CONNECTION_OPERATIONS.begin(), CONNECTION_OPERATIONS.end(), request.op) != CONNECTION_OPERATIONS.end();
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

/// @brief 物理の問い合わせ入力に含まれる、向き (float3) のバイト数。
constexpr uint32_t DIRECTION_BYTES = 3 * sizeof(float);
/// @brief 物理の問い合わせ入力に含まれる、レイヤーとトリガー指定 (uint32 が 2 つ) のバイト数。
constexpr uint32_t FILTER_HEADER_BYTES = 2 * sizeof(uint32_t);
/// @brief 生のバイト列を入力に取るサービス要求が最低限持つバイト数。
constexpr uint32_t MIN_RAW_PAYLOAD_BYTES = 8;
/// @brief 固定長パケットのサービス要求が最低限持つバイト数。
constexpr uint32_t MIN_SERVICE_PAYLOAD_BYTES = 24;
/// @brief ページ取得の応答バッファに許す最大のバイト数。
constexpr uint32_t MAX_PAGE_BYTES = 1048576;
/// @brief 変更要求に先に確保させる応答のバイト数。成功した変更を容量不足で再送しないための固定値。
constexpr uint32_t MUTATION_REPLY_BYTES = 1024;
/// @brief 画面解像度の一覧の照会が持つ固定入力のバイト数。
constexpr size_t DISPLAY_MODE_QUERY_BYTES = 24;
/// @brief SCENE_FIND_NAME などの GUID 付き応答で許す GUID の最大長。
constexpr size_t MAX_GUID_BYTES = 64;

/// @brief 長さ付き文字列が並んだ入力を、先頭から順に読む。
struct TextReader {
    std::string_view bytes; ///< 読む入力の全体。
    size_t offset = 0; ///< 次に読む位置。

    /// @brief 入力から文字列を 1 つ取り出す。長さが範囲を超えるか NUL を含めば失敗にする。
    /// @param[out] value 取り出した文字列。入力のバイト列を借りる。
    /// @return 取り出せたら true。
    bool Text(std::string_view& value)
    {
        uint32_t length = 0;
        if (!managed_detail::Read(bytes, offset, length) || length > bytes.size() - offset) {
            return false;
        }
        value = bytes.substr(offset, length);
        offset += length;
        return value.find('\0') == std::string_view::npos;
    }
};

/// @brief 応答を先頭から並べながら、指定の範囲だけを出力バッファへ書く。全体の一時文字列は作らない。
struct RangeWriter {
    char* output; ///< 出力バッファ。
    uint32_t capacity; ///< 出力バッファの容量。
    uint64_t start; ///< 書き始める応答内の位置。
    uint64_t cursor = 0; ///< ここまでに並べた応答内の位置。
    uint32_t written = 0; ///< バッファへ書いたバイト数。

    /// @brief 応答の末尾へバイト列を並べ、書き始めの位置以降の部分だけをバッファへ写す。
    /// @param[in] data 並べるバイト列。
    /// @param[in] length バイト数。
    void Append(const char* data, size_t length)
    {
        const uint64_t end = cursor + length;
        if (end > start && written < capacity) {
            const size_t skip = start > cursor ? static_cast<size_t>(start - cursor) : 0;
            const size_t bytes = std::min(length - skip, static_cast<size_t>(capacity - written));
            if (bytes) {
                std::memcpy(output + written, data + skip, bytes);
            }
            written += static_cast<uint32_t>(bytes);
        }
        cursor = end;
    }

    /// @brief 値をそのままのバイト列として応答の末尾へ並べる。
    template <typename T>
    void Scalar(const T& value)
    {
        Append(std::bit_cast<const char*>(&value), sizeof(value));
    }
};

/// @brief サービス呼び出しの結果を応答へ並べるための大きさと、文字列の取り出し方。
struct ServiceReplyLayout {
    const managed_detail::ManagedServiceResult& result; ///< サービスが返した結果。
    bool blend = false; ///< Animator のブレンド重みを返す要求か。
    size_t valueCount = 0; ///< 値の個数。
    size_t textCount = 0; ///< 文字列の個数。
    std::string_view guid; ///< 結果のオブジェクトの GUID。無ければ空。
    uint64_t total = 0; ///< 応答全体のバイト数。

    /// @brief index 番目の文字列を返す。借用文字列は末尾に並ぶ。
    std::string_view TextAt(size_t index) const
    {
        if (blend) {
            return result.blendWeights[index].first;
        }
        if (index == result.text.size() && result.hasBorrowedText) {
            return result.borrowedText;
        }
        return result.text[index];
    }
};

}

/// @brief NativeDispatch 1 回分の呼び出し。要求・応答の書き出しと、呼び出しスコープが決まる前の検査を持つ。
struct ManagedScriptRuntime::Impl::NativeCall {
    ManagedScriptRuntime& runtime; ///< 唯一のランタイム。
    Impl& impl; ///< ランタイムの非公開状態。
    const ManagedBridgeRequest* request; ///< 呼び出し側の要求。
    ManagedBridgeReply* reply; ///< 呼び出し側の応答。初期化済み。

    /// @brief 状態コードを応答へ書き、ABI の戻り値へ変換する。
    int32_t Finish(ManagedBridgeStatus status) const
    {
        reply->status = status;
        return static_cast<int32_t>(status);
    }

    /// @brief 文字列を出力バッファへ書く。容量不足でも応答には必要なバイト数を載せ、呼び出し側が取り直せるようにする。
    int32_t Output(std::string_view text) const
    {
        if (text.size() > (std::numeric_limits<uint32_t>::max)()) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        reply->outputBytes = static_cast<uint32_t>(text.size());
        if (text.size() > request->outputCapacity) {
            return Finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        if (text.empty()) {
            return Finish(ManagedBridgeStatus::OK);
        }
        if (!request->output) {
            return Finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        std::memcpy(request->output, text.data(), text.size());
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief 要求の入力バイト列を文字列として見る。入力が無ければ空。
    std::string_view Input() const
    {
        return std::string_view(request->input ? request->input : "", request->inputBytes);
    }

    /// @brief GUID 文字列からオブジェクト参照を解決し、Managed 側のハンドルを応答に詰める。
    /// @param[in,out] ownerAdapter 参照を解決する所有者。
    int32_t ResolveGuid(ManagedScriptAdapter& ownerAdapter) const
    {
        ScriptObjectReference reference;
        reference.guid.assign(request->input ? request->input : "", request->inputBytes);
        if (!runtime.ResolveReference(ownerAdapter, reference)) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (reference.id.IsValid()) {
            GameObject* object = ownerAdapter.m_scene->GetGameObject(reference.id);
            reply->integer = std::bit_cast<int64_t>(impl.instances.RegisterObject(*ownerAdapter.m_scene, *object));
            reply->callId = ownerAdapter.m_scene->GetRenderSceneGeneration();
        }
        reply->valueKind = ManagedValueKind::GAME_OBJECT;
        return Output(reference.guid);
    }

    /// @brief 保存 ID を持つ有効なスクリプトが対象に付いているかを照会する。
    /// @param[in] target 照会する対象。nullptr なら「付いていない」を返す。
    int32_t HasScriptEntry(GameObject* target) const
    {
        // 保存 ID による照会だけを受け付ける。入力は終端を含まないバイト列。
        const bool isSavedScriptQuery = request->flags == 2 && request->index == UINT32_MAX;
        if (!isSavedScriptQuery || request->inputBytes == 0 || request->inputBytes > 128) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (target && !target->GetScene()) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view savedId(request->input, request->inputBytes);
        if (savedId.find('\0') != std::string_view::npos) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        reply->integer = 0;
        const auto* component = target ? target->GetComponent<ScriptComponent>() : nullptr;
        if (!component) {
            return Finish(ManagedBridgeStatus::OK);
        }
        for (const auto& entry : component->scripts) {
            if (!entry.m_pendingRemoval && entry.savedScriptId == savedId) {
                reply->integer = 1;
                break;
            }
        }
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief GUID が一致するオブジェクトを 1 つだけ探す。同じ GUID が複数ある場合は、誤った個体へ参照を結び付けないように拒否する。
    /// @param[in,out] scene 探す Scene。
    /// @param[in] guid 探す GUID。
    /// @param[out] target 見つけたオブジェクト。
    /// @return 見つかれば OK。無ければ NOT_FOUND、複数あれば INVALID_ARGUMENT。
    static ManagedBridgeStatus FindUniqueObject(Scene& scene, std::string_view guid, GameObject*& target)
    {
        target = nullptr;
        for (auto& object : scene.GameObjects()) {
            if (object.instanceId != guid) {
                continue;
            }
            if (target) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            target = &object;
        }
        return target ? ManagedBridgeStatus::OK : ManagedBridgeStatus::NOT_FOUND;
    }

    /// @brief 保存 ID のスクリプトを対象から探し、応答へ個体 ID を載せ、生成時の識別子を返す。
    /// @param[in] target スクリプトを持つオブジェクト。
    /// @param[in] savedId 探すスクリプトの保存 ID。
    /// @param[out] referenceBirth 見つけたスクリプトの生成時の識別子。
    ManagedBridgeStatus ResolveScriptReference(GameObject& target, std::string_view savedId, std::string& referenceBirth) const
    {
        if (!ScriptFactory::IsValidSavedScriptId(savedId)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        auto* scripts = target.GetComponent<ScriptComponent>();
        if (!scripts) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        ManagedScriptAdapter* resolved = nullptr;
        for (auto& entry : scripts->scripts) {
            if (entry.m_pendingRemoval || entry.savedScriptId != savedId) {
                continue;
            }
            if (resolved) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            resolved = runtime.FindAdapter(entry.script.get());
        }
        if (!resolved) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        reply->instanceId = resolved->InstanceId();
        referenceBirth = resolved->m_referenceBirth;
        return ManagedBridgeStatus::OK;
    }

    /// @brief 内蔵コンポーネントの存在と寿命識別子を確かめる。
    /// @param[in] target コンポーネントを持つオブジェクト。
    /// @param[in] savedId 保存 ID の欄。内蔵コンポーネント参照では空でなければならない。
    /// @param[out] lifetime 登録の寿命識別子。
    ManagedBridgeStatus ResolveBuiltinReference(GameObject& target, std::string_view savedId, uint64_t& lifetime) const
    {
        if (!savedId.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (managed_detail::ManagedObjectControls::IsPendingComponentRemoval(target, request->index)) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        bool exists = false;
        const auto status = managed_detail::ManagedObjectControls::Component(target, request->index, ManagedBridgeOp::COMPONENT_READ, exists, &lifetime);
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
        if (!exists || (request->index != 0 && !lifetime)) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        return ManagedBridgeStatus::OK;
    }

    /// @brief GUID と保存 ID の組から、スクリプトまたは内蔵コンポーネントの参照を解決する。
    /// @param[in,out] ownerAdapter 参照を解決する所有者。
    int32_t ResolveComponent(ManagedScriptAdapter& ownerAdapter) const
    {
        if (!ownerAdapter.HasLiveContext() || request->flags) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }

        // 空でない GUID と保存 ID 欄を改行一つで区切る。内蔵コンポーネント参照では保存 ID 欄を空にする。
        const std::string_view input = Input();
        const size_t separator = input.find('\n');
        const bool malformed = separator == std::string_view::npos || separator == 0
            || input.find('\n', separator + 1) != std::string_view::npos || input.find('\0') != std::string_view::npos;
        if (malformed) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view guid = input.substr(0, separator);
        const std::string_view savedId = input.substr(separator + 1);
        GameObject* target = nullptr;
        auto status = FindUniqueObject(*ownerAdapter.m_scene, guid, target);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }

        // スクリプト参照には保存 ID と生成時の識別子、内蔵コンポーネント参照には登録の寿命識別子を返す。
        uint64_t lifetime = 0;
        std::string referenceBirth;
        const bool isScript = request->index == UINT32_MAX;
        status = isScript ? ResolveScriptReference(*target, savedId, referenceBirth) : ResolveBuiltinReference(*target, savedId, lifetime);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        const uint64_t objectId = impl.instances.RegisterObject(*ownerAdapter.m_scene, *target);
        if (request->index == 0) {
            lifetime = objectId;
        }
        reply->integer = std::bit_cast<int64_t>(objectId);
        reply->callId = ownerAdapter.m_scene->GetRenderSceneGeneration();
        reply->generation = lifetime;
        return Output(isScript ? std::string(guid) + '\n' + referenceBirth : std::string(guid));
    }

    /// @brief 初期化中に照会を届ける準備中のアダプターを探す。
    /// @return 準備中のアダプター。無ければ nullptr。
    ManagedScriptAdapter* FindPreparingAdapter() const
    {
        if (impl.instances.preparation) {
            return impl.instances.preparation;
        }
        const auto& candidates = impl.instances.settingsPreparation;
        const auto found = std::find_if(candidates.begin(), candidates.end(), [&](const ManagedScriptAdapter* adapter) {
            return request->generation == adapter->Generation() && request->instanceId == adapter->InstanceId() && request->ownerId == adapter->OwnerId();
        });
        return found != candidates.end() ? *found : nullptr;
    }

    /// @brief 準備中の COMPONENT_READ を処理する。保存 ID の照会と、内蔵コンポーネントの存在・寿命の読み取り。
    /// @param[in,out] preparing 準備中のアダプター。
    int32_t ReadPreparedComponent(ManagedScriptAdapter& preparing) const
    {
        GameObject* target = preparing.HasLiveContext()
            ? impl.instances.ResolveObject(*preparing.m_scene, std::bit_cast<uint64_t>(request->integer)) : nullptr;
        if (request->flags == 2) {
            return HasScriptEntry(target);
        }
        if (request->flags > 1 || request->index == UINT32_MAX || request->inputBytes) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (!request->flags && std::bit_cast<uint64_t>(request->integer) != preparing.m_objectId) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if (!target) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        bool exists = false;
        uint64_t lifetime = 0;
        const auto status = managed_detail::ManagedObjectControls::Component(*target, request->index,
            ManagedBridgeOp::COMPONENT_READ, exists, request->flags ? &lifetime : nullptr);
        if (request->index == 0 && exists) {
            lifetime = std::bit_cast<uint64_t>(request->integer);
        }
        reply->integer = request->flags ? std::bit_cast<int64_t>(lifetime) : (exists ? 1 : 0);
        return Finish(status);
    }

    /// @brief 準備中の呼び出しを処理する。所有者の世代が一致することを確かめてから、GUID・コンポーネント参照の解決と生存確認だけを行う。
    /// @param[in,out] preparing 準備中のアダプター。
    int32_t RunPreparationQuery(ManagedScriptAdapter& preparing) const
    {
        const bool matchesPreparationOwner = request->generation == preparing.Generation()
            && request->instanceId == preparing.InstanceId() && request->ownerId == preparing.OwnerId();
        if (std::this_thread::get_id() != impl.loader.mainThread || request->callId || !matchesPreparationOwner) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if (request->op == ManagedBridgeOp::RESOLVE_GUID) {
            return ResolveGuid(preparing);
        }
        if (request->op == ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE) {
            return ResolveComponent(preparing);
        }
        if (request->op == ManagedBridgeOp::COMPONENT_READ) {
            return ReadPreparedComponent(preparing);
        }
        reply->valueKind = ManagedValueKind::BOOL;
        reply->integer = preparing.HasLiveContext()
            && impl.instances.ResolveObject(*preparing.m_scene, std::bit_cast<uint64_t>(request->integer)) ? 1 : 0;
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief 通常の要求を、実行中のコールバックのスレッド・世代・所有者・権限に結び付けて検査する。
    /// @param[in] scope 実行中のコールバックの呼び出しスコープ。
    ManagedBridgeStatus CheckCallScope(const ManagedCallScope::Scope& scope) const
    {
        const bool matchesScope = std::this_thread::get_id() == impl.loader.mainThread && scope.callId && request->callId == scope.callId
            && request->generation == scope.generation && request->instanceId == scope.instanceId && request->ownerId == scope.ownerId;
        const std::string_view policy = ManagedCallbackPolicy(scope.callback);
        const bool allowedByPolicy = policy != "no_engine_api"
            && (policy != "subscription_only" || IsConnectionOperation(*request))
            && (policy != "draw_readonly" || IsDrawOperation(*request));
        return matchesScope && allowedByPolicy ? ManagedBridgeStatus::OK : ManagedBridgeStatus::INVALID_SCOPE;
    }

    /// @brief 呼び出しの所有者を引き当て、世代と実行コンテキストが生きていることを確かめる。
    /// @param[out] adapter 見つけた所有者のアダプター。
    ManagedBridgeStatus FindOwnerAdapter(ManagedScriptAdapter*& adapter) const
    {
        const auto owner = impl.instances.adapters.find(request->ownerId);
        if (owner == impl.instances.adapters.end()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        adapter = owner->second;
        if (adapter->m_generation != request->generation || adapter->m_instanceId != request->instanceId) {
            return ManagedBridgeStatus::STALE_GENERATION;
        }
        if (!adapter->HasLiveContext()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (adapter->Generation() != impl.loader.generation) {
            return ManagedBridgeStatus::STALE_GENERATION;
        }
        return ManagedBridgeStatus::OK;
    }

    /// @brief 通常の要求を検査し、操作ごとの処理へ振り分ける。
    int32_t RunScoped() const;

    /// @brief パケットの版と入力領域を検査し、準備中の照会か通常の要求かに分けて処理する。
    int32_t Run() const
    {
        if (request->abiVersion != kManagedBridgeAbiVersion) {
            return Finish(ManagedBridgeStatus::ABI_MISMATCH);
        }
        if (request->inputBytes && !request->input) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (request->op == ManagedBridgeOp::DIAGNOSTIC) {
            FBZZ_LOG_ERROR("Managed Script: %s", std::string(Input()).c_str());
            return Finish(ManagedBridgeStatus::OK);
        }

        // 初期化中は通常のコールバック ID がまだないため、準備中のアダプターへ照会を届ける。
        const bool isPreparationQuery = request->op == ManagedBridgeOp::RESOLVE_GUID
            || request->op == ManagedBridgeOp::RESOLVE_COMPONENT_REFERENCE
            || request->op == ManagedBridgeOp::OBJECT_IS_ALIVE
            || request->op == ManagedBridgeOp::COMPONENT_READ;
        ManagedScriptAdapter* preparing = FindPreparingAdapter();
        if (isPreparationQuery && preparing) {
            return RunPreparationQuery(*preparing);
        }
        return RunScoped();
    }
};

/// @brief 呼び出しスコープと所有者が確定した後の要求。操作ごとの処理 (Handle*) を持ち、表引きで振り分けられる。
struct ManagedScriptRuntime::Impl::ScopedCall : NativeCall {
    /// @brief 操作ごとの処理。応答の状態コードを ABI の戻り値で返す。
    using Handler = int32_t (ScopedCall::*)();

    ManagedScriptAdapter& adapter; ///< 呼び出しの所有者。世代と実行コンテキストが生きている。
    Scene& scene; ///< 所有者が属する Scene。
    const ManagedCallScope::Scope& scope; ///< 実行中のコールバックの呼び出しスコープ。
    GameObject* target; ///< 要求の integer が指すオブジェクト。解決できなければ nullptr。

    /// @param[in] base 検査済みの要求と応答。
    /// @param[in,out] ownerAdapter 呼び出しの所有者。
    /// @param[in] callScope 実行中のコールバックの呼び出しスコープ。
    ScopedCall(const NativeCall& base, ManagedScriptAdapter& ownerAdapter, const ManagedCallScope::Scope& callScope)
        : NativeCall(base)
        , adapter(ownerAdapter)
        , scene(*ownerAdapter.m_scene)
        , scope(callScope)
        , target(base.impl.instances.ResolveObject(*ownerAdapter.m_scene, std::bit_cast<uint64_t>(base.request->integer)))
    {
    }

    /// @brief 一括転送へ渡す、トークンからオブジェクトを解決する関数。別の Scene のトークンは SCENE_MISMATCH にする。
    /// @param[in] state ScopedCall。
    /// @param[in] token 解決するトークン。
    /// @param[out] object 解決したオブジェクト。
    static ManagedBridgeStatus ResolveObjectToken(void* state, uint64_t token, GameObject*& object)
    {
        auto& call = *static_cast<ScopedCall*>(state);
        const auto found = call.impl.instances.objects.Find(token);
        if (found && found->scene != &call.scene) {
            return ManagedBridgeStatus::SCENE_MISMATCH;
        }
        object = call.impl.instances.ResolveObject(call.scene, token);
        return ManagedBridgeStatus::OK;
    }

    /// @brief 0 を「指定なし」とみなして、トークンからオブジェクトを解決する。
    /// @param[in] token 解決するトークン。0 なら object を nullptr にして成功する。
    /// @param[out] object 解決したオブジェクト。
    /// @return 別の Scene のトークンは SCENE_MISMATCH、解決できなければ NOT_FOUND。
    ManagedBridgeStatus ResolveOptionalObject(uint64_t token, GameObject*& object) const
    {
        object = nullptr;
        const auto found = impl.instances.objects.Find(token);
        if (found && found->scene != &scene) {
            return ManagedBridgeStatus::SCENE_MISMATCH;
        }
        object = token ? impl.instances.ResolveObject(scene, token) : nullptr;
        return token && !object ? ManagedBridgeStatus::NOT_FOUND : ManagedBridgeStatus::OK;
    }

    /// @brief 一括転送の経路に載る形式 (flags の上位ビットが 0 でない) の要求か。
    bool HasBatchPhase() const
    {
        return (request->flags >> 8) != 0;
    }

    /// @brief 解決したオブジェクトを応答に詰める。
    int32_t ObjectReply(GameObject& object)
    {
        reply->valueKind = ManagedValueKind::GAME_OBJECT;
        reply->integer = std::bit_cast<int64_t>(impl.instances.RegisterObject(scene, object));
        reply->callId = scene.GetRenderSceneGeneration();
        return Output(object.instanceId);
    }

    /// @brief 容量を超える結果を一時転送として保持し、BUFFER_TOO_SMALL で呼び出し側にページ取得を促す。
    /// @param[in] bytes 保持する結果のバイト列。
    /// @param[in] count 結果の件数。
    int32_t OpenReadAndFinish(std::string&& bytes, uint32_t count)
    {
        const auto captured = impl.bridges.batchTransfers.OpenRead(scene, *request, std::move(bytes), count, *reply);
        return Finish(captured == ManagedBridgeStatus::OK ? ManagedBridgeStatus::BUFFER_TOO_SMALL : captured);
    }

    /// @brief 同じ世代・Scene で生きている所有者を、スクリプトの個体 ID から探す。
    /// @param[in] instanceId 探す個体 ID。
    /// @return 見つからなければ nullptr。
    ManagedScriptAdapter* FindLiveReceiver(uint64_t instanceId) const
    {
        for (const auto& item : impl.instances.adapters) {
            ManagedScriptAdapter* candidate = item.second;
            if (candidate->InstanceId() == instanceId && candidate->Generation() == impl.loader.generation
                && candidate->HasLiveContext() && candidate->m_scene == &scene) {
                return candidate;
            }
        }
        return nullptr;
    }

    /// @brief RESOLVE_GUID: GUID からオブジェクト参照を解決する。
    int32_t HandleResolveGuid()
    {
        return ResolveGuid(adapter);
    }

    /// @brief RESOLVE_COMPONENT_REFERENCE: GUID と保存 ID からコンポーネント参照を解決する。
    int32_t HandleResolveComponentReference()
    {
        return ResolveComponent(adapter);
    }

    /// @brief 遅延・Tween・イベントの要求が先頭に持つ受け取り側の個体 ID を読み、受け取り側を探す。
    /// @param[in] requiresReceiverOnly true なら入力が個体 ID だけ (8 バイト) でなければ拒否する。
    /// @param[out] receiver 見つけた受け取り側。
    /// @param[out] offset 個体 ID の直後の位置。
    ManagedBridgeStatus FindJobReceiver(bool requiresReceiverOnly, ManagedScriptAdapter*& receiver, size_t& offset) const
    {
        const std::string_view input = Input();
        offset = 0;
        uint64_t receiverId = 0;
        if (!managed_detail::Read(input, offset, receiverId) || (requiresReceiverOnly && input.size() != 8)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        receiver = FindLiveReceiver(receiverId);
        return receiver ? ManagedBridgeStatus::OK : ManagedBridgeStatus::NOT_FOUND;
    }

    /// @brief REGISTER_DELAY / REGISTER_TWEEN: 受け取り側へ遅延・Tween を登録する。
    int32_t HandleRegisterJob()
    {
        ManagedScriptAdapter* receiver = nullptr;
        size_t offset = 0;
        const auto status = FindJobReceiver(true, receiver, offset);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        if (!ScriptProxyFor<ScriptSceneProxy>(receiver).IsActiveAndEnabled()) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        return Finish(managed_detail::RegisterManagedJob(*receiver, *request));
    }

    /// @brief SUBSCRIBE_EVENT: 受け取り側へイベントの購読を登録する。
    int32_t HandleSubscribeEvent()
    {
        ManagedScriptAdapter* receiver = nullptr;
        size_t offset = 0;
        const auto status = FindJobReceiver(false, receiver, offset);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        if (!ScriptProxyFor<ScriptSceneProxy>(receiver).IsActiveAndEnabled() || request->flags || request->index) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        return Finish(managed_detail::SubscribeManagedEvent(*receiver, std::bit_cast<uint64_t>(request->integer), Input().substr(offset)));
    }

    /// @brief CANCEL_JOB / UNSUBSCRIBE_EVENT: トークンで指した予約・購読を取り消す。
    int32_t HandleCancelJob()
    {
        ManagedScriptAdapter* receiver = nullptr;
        size_t offset = 0;
        const auto status = FindJobReceiver(true, receiver, offset);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        const uint64_t token = std::bit_cast<uint64_t>(request->integer);
        if (!token || request->flags || request->index) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        managed_detail::CancelManagedJob(*receiver, token);
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief CANCEL_OWNER: 受け取り側のすべての予約・購読を取り消す。
    int32_t HandleCancelOwner()
    {
        ManagedScriptAdapter* receiver = nullptr;
        size_t offset = 0;
        const auto status = FindJobReceiver(true, receiver, offset);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        if (request->integer || request->flags || request->index) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        managed_detail::CancelManagedOwner(*receiver);
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief PUBLISH_EVENT: イベントを購読者へ配る。
    int32_t HandlePublishEvent()
    {
        return Finish(managed_detail::PublishManagedEvent(Input()));
    }

    /// @brief READ_ASSET の flags=1: データアセットを読み、続きの読み取りに使うトークンを発行する。
    int32_t OpenAssetRead()
    {
        auto& callScope = impl.calls;
        if (request->integer || request->index || request->reserved0 || request->reserved1 || callScope.assetReadIdsExhausted || callScope.assetReads.size() >= 32) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::string json;
        const auto status = managed_detail::ReadDataAsset(Input(), json);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        const uint64_t token = callScope.nextAssetRead;
        if (token == UINT64_MAX) {
            callScope.assetReadIdsExhausted = true;
        } else {
            ++callScope.nextAssetRead;
        }
        reply->integer = std::bit_cast<int64_t>(token);
        reply->generation = json.size();
        callScope.assetReads.emplace(token, ManagedCallScope::AssetRead{scope, scene.GetRenderSceneGeneration(), adapter.m_objectId, std::move(json)});
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief READ_ASSET の flags=2 / 3: 発行済みトークンの内容を範囲で読むか、トークンを破棄する。
    int32_t ReadAssetChunk()
    {
        const uint64_t token = std::bit_cast<uint64_t>(request->integer);
        const auto found = impl.calls.assetReads.find(token);
        if (found == impl.calls.assetReads.end()) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        const auto& captured = found->second;
        const bool sameCaller = captured.caller.generation == scope.generation && captured.caller.instanceId == scope.instanceId
            && captured.caller.ownerId == scope.ownerId && captured.caller.callId == scope.callId
            && captured.sceneLifetime == scene.GetRenderSceneGeneration() && captured.objectId == adapter.m_objectId;
        if (!sameCaller) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if (request->flags == 3) {
            impl.calls.assetReads.erase(found);
            return Finish(ManagedBridgeStatus::OK);
        }
        if (request->flags != 2 || request->inputBytes || request->index > 65536) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const uint64_t offset = static_cast<uint64_t>(request->reserved0) | (static_cast<uint64_t>(request->reserved1) << 32);
        if (offset > captured.bytes.size()) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const size_t count = std::min<size_t>(request->index, captured.bytes.size() - static_cast<size_t>(offset));
        reply->generation = captured.bytes.size();
        reply->integer = std::bit_cast<int64_t>(offset + count);
        reply->flags = offset + count == captured.bytes.size() ? 1U : 0U;
        return Output(std::string_view(captured.bytes).substr(static_cast<size_t>(offset), count));
    }

    /// @brief READ_ASSET: アセットの読み取りを開く (flags=1)、または範囲読み取り・破棄をする。
    int32_t HandleReadAsset()
    {
        return request->flags == 1 ? OpenAssetRead() : ReadAssetChunk();
    }

    /// @brief バッチ転送の経路へ要求を渡す。
    ManagedBridgeStatus RunBatchTransfer()
    {
        return impl.bridges.batchTransfers.Run(scene, *request, *reply, impl.bridges.transformBatch, &ResolveObjectToken, this);
    }

    /// @brief 一括破棄の対象を、入力のトークン列から集める。全対象が同じシーンに属さなければ失敗にする。
    /// @param[out] targets 破棄する対象。トークンが 0 の要素は nullptr。
    ManagedBridgeStatus CollectDestroyTargets(std::vector<GameObject*>& targets) const
    {
        targets.reserve(request->index);
        const std::string_view input = Input();
        size_t offset = 0;
        for (uint32_t index = 0; index < request->index; ++index) {
            uint64_t token = 0;
            uint64_t lifetime = 0;
            if (!managed_detail::Read(input, offset, token) || !managed_detail::Read(input, offset, lifetime)
                || (token != 0 && lifetime == 0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (lifetime && lifetime != scene.GetRenderSceneGeneration()) {
                return ManagedBridgeStatus::SCENE_MISMATCH;
            }
            const auto found = impl.instances.objects.Find(token);
            if (found && found->scene != &scene) {
                return ManagedBridgeStatus::SCENE_MISMATCH;
            }
            targets.push_back(token ? impl.instances.ResolveObject(scene, token) : nullptr);
        }
        return ManagedBridgeStatus::OK;
    }

    /// @brief OBJECTS_DESTROY: 複数のオブジェクトを一括で破棄する。
    int32_t HandleObjectsDestroy()
    {
        if (HasBatchPhase()) {
            return Finish(RunBatchTransfer());
        }
        const uint64_t referenceBytes = static_cast<uint64_t>(request->index) * kManagedBatchReferenceBytes;
        if (request->flags || !std::isfinite(request->x) || request->x < 0.0f || request->inputBytes != referenceBytes) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::vector<GameObject*> targets;
        const auto status = CollectDestroyTargets(targets);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        return Finish(managed_detail::ManagedObjectLifecycle::DestroyMany(scene, targets, request->x, reply->index, reply->flags));
    }

    /// @brief OBJECTS_READ_WORLD_POSITIONS / SET_WORLD_POSITIONS / TRANSLATE_WORLD: 複数オブジェクトのワールド座標を一括で読み書きする。
    int32_t HandleObjectsWorldTransform()
    {
        if (HasBatchPhase()) {
            return Finish(RunBatchTransfer());
        }
        return Finish(impl.bridges.transformBatch.Run(scene, *request, *reply, &ResolveObjectToken, this));
    }

    /// @brief AI_CROWD_STEP: AI の群衆の更新 (index 0) と姿勢の転送 (index 1)。
    int32_t HandleAiCrowdStep()
    {
        if (request->index == 0) {
            return Finish(impl.bridges.aiCrowdTransfer.Run(*request, *reply));
        }
        if (request->index != 1) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        return Finish(impl.bridges.aiPoseTransfer.Run(scene, *request, *reply, &ResolveObjectToken, this));
    }

    /// @brief 画面解像度の一覧の照会 (自分自身を対象にした固定形式の要求だけ) を処理する。
    int32_t ReadDisplayModes()
    {
        if (request->flags != 1 || !target || target != adapter.m_gameObject
            || request->inputBytes != DISPLAY_MODE_QUERY_BYTES || !request->input
            || std::any_of(request->input, request->input + DISPLAY_MODE_QUERY_BYTES, [](char value) { return value != 0; })) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (!core::Application::Get().GetWindowWidth()) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        const auto modes = ScriptProxyFor<ScriptDisplayProxy>(adapter).EnumResolutions();
        if (modes.size() > UINT32_MAX) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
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
            return OpenReadAndFinish(std::move(bytes), static_cast<uint32_t>(modes.size()));
        }
        return Output(bytes);
    }

    /// @brief SERVICE_DISPLAY: snapshot の読み取り、解像度の一覧の照会、または固定長パケットのサービス呼び出し。
    int32_t HandleDisplay()
    {
        if (request->flags >> DISPLAY_SNAPSHOT_FLAG_SHIFT) {
            return Finish(impl.bridges.batchTransfers.ReadSnapshot(scene, *request, *reply));
        }
        if (request->index == DISPLAY_MODE_QUERY_INDEX) {
            return ReadDisplayModes();
        }
        if (!target) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return HandleServicePacket();
    }

    /// @brief サービス要求の入力の大きさ・flags・応答バッファを検査する。
    /// @param[in] paged ページ取得の要求か。
    /// @param[in] rawRule 生のバイト列を入力に取る要求なら、その規則。そうでなければ nullptr。
    ManagedBridgeStatus CheckServiceInput(bool paged, const RawPayloadRule* rawRule) const
    {
        // 独自パケットのうち変更専用の要求は、読み取りやページ取得のフラグを受け付けない。
        // 入力の最小サイズと、ページ取得の応答バッファも検査する。
        const uint32_t minInputBytes = rawRule ? MIN_RAW_PAYLOAD_BYTES : MIN_SERVICE_PAYLOAD_BYTES;
        const bool invalidFlags = (!paged && request->flags > 1) || (rawRule && rawRule->rejectsFlags && request->flags);
        const bool invalidPageBuffer = paged && (!request->output || !request->outputCapacity || request->outputCapacity > MAX_PAGE_BYTES);
        if (invalidFlags || request->inputBytes < minInputBytes || invalidPageBuffer) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        // 変更要求には固定最大応答を先に要求し、成功した変更を容量不足で再送しない。
        if (!(request->flags & 1U) && (!request->output || request->outputCapacity < MUTATION_REPLY_BYTES)) {
            reply->outputBytes = MUTATION_REPLY_BYTES;
            return ManagedBridgeStatus::BUFFER_TOO_SMALL;
        }
        return ManagedBridgeStatus::OK;
    }

    /// @brief サービスを実行する所有者を決める。Cursor の受け取り側の個体を持つ要求は、その個体へ転送する。
    /// @param[in,out] serviceRequest サービスへ渡す要求。転送先があれば ownerId を差し替える。
    /// @param[out] serviceOwner サービスを実行する所有者。
    ManagedBridgeStatus SelectServiceOwner(ManagedBridgeRequest& serviceRequest, ManagedScriptAdapter*& serviceOwner) const
    {
        serviceOwner = &adapter;
        if (request->op != ManagedBridgeOp::SERVICE_CURSOR || request->index > CURSOR_RECEIVER_MAX_INDEX) {
            return ManagedBridgeStatus::OK;
        }
        uint64_t receiverOwner = 0;
        if (!managed_detail::ManagedServicesBridge::CursorOwner(serviceRequest, receiverOwner)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto receiver = impl.instances.adapters.find(receiverOwner);
        if (receiver == impl.instances.adapters.end() || receiver->second->Generation() != impl.loader.generation
            || !receiver->second->HasLiveContext() || receiver->second->m_scene != &scene || receiver->second->m_gameObject != target) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        serviceOwner = receiver->second;
        if (request->index == 0 && (serviceOwner->IsRuntimeFaulted() || serviceOwner->RequirementsBlocked()
            || !ScriptProxyFor<ScriptSceneProxy>(serviceOwner).IsActiveAndEnabled())) {
            return ManagedBridgeStatus::INVALID_SCOPE;
        }
        serviceRequest.ownerId = receiverOwner;
        return ManagedBridgeStatus::OK;
    }

    /// @brief サービスを実行する。Joint の生のバイト列は専用の経路、それ以外は共通のサービス呼び出しへ渡す。
    /// @param[in] rawRule 生のバイト列を入力に取る要求なら、その規則。
    /// @param[in] serviceRequest サービスへ渡す要求。
    /// @param[in,out] serviceOwner サービスを実行する所有者。
    /// @param[in] related 入力の先頭に指定された関連オブジェクト。
    /// @param[out] result サービスの結果。
    ManagedBridgeStatus RunService(const RawPayloadRule* rawRule, const ManagedBridgeRequest& serviceRequest,
        ManagedScriptAdapter& serviceOwner, GameObject* related, managed_detail::ManagedServiceResult& result)
    {
        const bool fixedUpdate = scope.callback == ManagedCallback::FIXED_UPDATE;
        if (rawRule && rawRule->kind == RawPayloadKind::JOINT) {
            return impl.bridges.servicesBridge.RunJointPacket({scene, *target, *request, &ResolveObjectToken, this, fixedUpdate}, result);
        }
        const bool collisionCallback = scope.callback >= ManagedCallback::COLLISION_ENTER && scope.callback <= ManagedCallback::TRIGGER_EXIT;
        return impl.bridges.servicesBridge.Run({scene, serviceOwner, *target, related, fixedUpdate, collisionCallback}, serviceRequest, result);
    }

    /// @brief 結果を呼び出し側の形式 (値・文字列・オブジェクトの ID・GUID) に並べるための大きさを求める。
    /// @param[in,out] layout 結果を渡し、大きさを受け取る。
    ManagedBridgeStatus MeasureServiceReply(ServiceReplyLayout& layout) const
    {
        const auto& result = layout.result;
        layout.valueCount = layout.blend ? result.blendWeights.size() : result.values.size();
        const size_t borrowedCount = result.hasBorrowedText ? 1U : 0U;
        layout.textCount = layout.blend ? result.blendWeights.size() : result.text.size() + borrowedCount;
        if (layout.valueCount > UINT32_MAX || layout.textCount > UINT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (result.object && (result.object->GetScene() != &scene || scene.GetGameObject(result.object->GetID()) != result.object)) {
            return ManagedBridgeStatus::SCENE_MISMATCH;
        }
        layout.guid = result.object ? std::string_view(result.object->instanceId) : std::string_view{};
        uint64_t total = 20 + static_cast<uint64_t>(layout.valueCount) * 4 + layout.guid.size();
        for (size_t index = 0; index < layout.textCount; ++index) {
            const auto text = layout.TextAt(index);
            if (text.size() > UINT32_MAX || UINT64_MAX - total < text.size() + 4) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            total += text.size() + 4;
        }
        layout.total = total;
        return ManagedBridgeStatus::OK;
    }

    /// @brief 結果を、値・文字列・オブジェクトの ID・GUID の順に並べて書き出す。
    /// @param[in] layout 並べる結果と大きさ。
    /// @param[in,out] writer 書き出し先。
    void EncodeServiceReply(const ServiceReplyLayout& layout, RangeWriter& writer)
    {
        const auto& result = layout.result;
        writer.Scalar(static_cast<uint32_t>(layout.valueCount));
        writer.Scalar(static_cast<uint32_t>(layout.textCount));
        for (size_t index = 0; index < layout.valueCount; ++index) {
            writer.Scalar(layout.blend ? result.blendWeights[index].second : result.values[index]);
        }
        for (size_t index = 0; index < layout.textCount; ++index) {
            const auto text = layout.TextAt(index);
            writer.Scalar(static_cast<uint32_t>(text.size()));
            writer.Append(text.data(), text.size());
        }
        writer.Scalar(result.object ? impl.instances.RegisterObject(scene, *result.object) : uint64_t{0});
        writer.Scalar(static_cast<uint32_t>(layout.guid.size()));
        writer.Append(layout.guid.data(), layout.guid.size());
    }

    /// @brief サービスの結果を応答へ書く。ページ取得なら要求された範囲、そうでなければ全体を書き出す。
    /// @param[in] result サービスの結果。
    /// @param[in] paged ページ取得の要求か。
    int32_t WriteServiceResult(const managed_detail::ManagedServiceResult& result, bool paged)
    {
        ServiceReplyLayout layout{result};
        layout.blend = request->op == ManagedBridgeOp::SERVICE_ANIMATOR
            && request->index == managed_detail::SelectorNumber(managed_detail::AnimatorSelector::GET_CURRENT_BLEND_WEIGHTS);
        const auto measured = MeasureServiceReply(layout);
        if (measured != ManagedBridgeStatus::OK) {
            return Finish(measured);
        }
        const uint64_t start = paged ? (static_cast<uint64_t>(request->reserved1) << 32) | request->reserved0 : 0;
        if (start > layout.total) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (!paged && (layout.total > request->outputCapacity || (layout.total && !request->output))) {
            reply->outputBytes = layout.total > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(layout.total);
            return Finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }

        // 必要範囲だけを caller buffer へ転送し、全応答 byte string を一時生成しない。
        RangeWriter writer{request->output, request->outputCapacity, start};
        EncodeServiceReply(layout, writer);
        reply->integer = result.integer;
        reply->callId = scene.GetRenderSceneGeneration();
        reply->outputBytes = writer.written;
        if (paged) {
            reply->generation = layout.total;
            reply->flags = start + writer.written == layout.total ? 1U : 0U;
        }
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief SERVICE_* と Collider・物理ボディの回転の呼び出し。パケットを検査してサービスへ渡し、結果を応答へ書き出す。target は呼び出し前に確かめてある。
    int32_t HandleServicePacket()
    {
        const bool paged = request->flags == 257U;
        const RawPayloadRule* rawRule = FindRawPayloadRule(*request);
        const auto inputStatus = CheckServiceInput(paged, rawRule);
        if (inputStatus != ManagedBridgeStatus::OK) {
            return Finish(inputStatus);
        }
        if (request->op == ManagedBridgeOp::SERVICE_MATERIAL && request->index == MATERIAL_READ_PACKET_INDEX) {
            return Finish(impl.bridges.servicesBridge.ReadMaterialPacket(scene, *target, *request, *reply));
        }

        // 入力の形式を検査して、関連オブジェクトを解決する。
        size_t offset = 0;
        uint64_t relatedId = 0;
        if (!rawRule && !managed_detail::Read(std::string_view(request->input, request->inputBytes), offset, relatedId)) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        GameObject* related = nullptr;
        const auto relatedStatus = ResolveOptionalObject(relatedId, related);
        if (relatedStatus != ManagedBridgeStatus::OK) {
            return Finish(relatedStatus);
        }

        // 呼び出しを組み立て、所有者のアダプターを決めてサービスを実行する。
        auto serviceRequest = *request;
        if (paged) {
            serviceRequest.flags = 1;
        }
        ManagedScriptAdapter* serviceOwner = nullptr;
        auto status = SelectServiceOwner(serviceRequest, serviceOwner);
        managed_detail::ManagedServiceResult result;
        if (status == ManagedBridgeStatus::OK) {
            status = RunService(rawRule, serviceRequest, *serviceOwner, related, result);
        }
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        return WriteServiceResult(result, paged);
    }

    /// @brief OBJECTS_OWN で渡されたオブジェクトのトークン列を、受け取り側が所有する一覧へ足す。
    /// @param[in,out] entities 受け取り側がすでに所有する Entity。重複せず追加する。
    ManagedBridgeStatus AppendOwnedEntities(std::vector<EntityID>& entities) const
    {
        size_t offset = 0;
        const std::string_view bytes = Input();
        for (uint32_t index = 0; index < request->index; ++index) {
            uint64_t token = 0;
            uint64_t lifetime = 0;
            if (!managed_detail::Read(bytes, offset, token) || !managed_detail::Read(bytes, offset, lifetime)
                || lifetime != scene.GetRenderSceneGeneration()) {
                return ManagedBridgeStatus::SCENE_MISMATCH;
            }
            GameObject* object = impl.instances.ResolveObject(scene, token);
            if (!object) {
                return ManagedBridgeStatus::NOT_FOUND;
            }
            if (std::find(entities.begin(), entities.end(), object->GetID()) == entities.end()) {
                entities.push_back(object->GetID());
            }
        }
        return ManagedBridgeStatus::OK;
    }

    /// @brief OBJECTS_OWN: 受け取り側の個体に、渡したオブジェクトを所有させる。
    int32_t HandleObjectsOwn()
    {
        if (!Script::IsInPlayMode() || request->flags
            || request->inputBytes != static_cast<uint64_t>(request->index) * 16U) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        ManagedScriptAdapter* receiver = FindLiveReceiver(std::bit_cast<uint64_t>(request->integer));
        if (!receiver) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }

        // すでに所有している生存中の Entity を引き継ぎ、渡されたオブジェクトを足して表へ登録する。
        std::vector<EntityID> entities;
        const auto previous = impl.instances.ownedObjects.find(receiver->OwnerId());
        if (previous != impl.instances.ownedObjects.end() && previous->second.scene == &scene && previous->second.lifetime == scene.GetRenderSceneGeneration()) {
            for (EntityID entity : previous->second.entities) {
                if (scene.GetGameObject(entity)) {
                    entities.push_back(entity);
                }
            }
        }
        const auto status = AppendOwnedEntities(entities);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        impl.instances.ownedObjects.insert_or_assign(receiver->OwnerId(), ManagedInstanceTable::OwnedObjects{&scene, scene.GetRenderSceneGeneration(), std::move(entities)});
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief OBJECT_READ: オブジェクトの属性を読む。index 5 は親のオブジェクトを返す。
    int32_t HandleObjectRead()
    {
        if (request->index == 5) {
            GameObject* parent = target->GetParent();
            return parent ? ObjectReply(*parent) : Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        std::string text;
        const auto status = managed_detail::ManagedObjectControls::Read(*target, request->index, *reply, text);
        return status == ManagedBridgeStatus::OK ? Output(text) : Finish(status);
    }

    /// @brief OBJECT_WRITE: オブジェクトの属性を書く。
    int32_t HandleObjectWrite()
    {
        if (request->flags) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view bytes = Input();
        size_t offset = 0;
        int64_t value = 0;
        if (!managed_detail::Read(bytes, offset, value)) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        return Finish(managed_detail::ManagedObjectControls::Write(*target, request->index, value, bytes.substr(offset)));
    }

    /// @brief OBJECT_SET_PARENT: 親を付け替える。トークン 0 は親を外す。
    int32_t HandleObjectSetParent()
    {
        if (!target || request->flags || request->index || request->inputBytes != 8) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        size_t offset = 0;
        uint64_t token = 0;
        if (!managed_detail::Read(Input(), offset, token)) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        GameObject* parent = nullptr;
        const auto status = ResolveOptionalObject(token, parent);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        reply->integer = managed_detail::ManagedObjectControls::SetParent(*target, parent) ? 1 : 0;
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief 内蔵コンポーネントの存在と寿命を確かめて応答へ載せる (COMPONENT_READ / ADD / REMOVE)。
    int32_t AccessBuiltinComponent()
    {
        if (request->flags > (request->op == ManagedBridgeOp::COMPONENT_READ ? 1U : 0U) || request->inputBytes) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        bool exists = false;
        uint64_t lifetime = 0;
        const auto status = managed_detail::ManagedObjectControls::Component(*target, request->index, request->op, exists,
            request->flags ? &lifetime : nullptr);
        if (request->index == 0 && exists) {
            lifetime = std::bit_cast<uint64_t>(request->integer);
        }
        if (request->flags) {
            reply->integer = std::bit_cast<int64_t>(lifetime);
        } else {
            reply->integer = exists ? 1 : 0;
        }
        if (status == ManagedBridgeStatus::INVALID_ARGUMENT && request->op == ManagedBridgeOp::COMPONENT_ADD
            && managed_detail::ManagedObjectControls::IsPendingComponentRemoval(*target, request->index)) {
            Output("The Component is pending removal; wait until Cleanup completes before adding this type.");
        }
        return Finish(status);
    }

    /// @brief COMPONENT_ADD (スクリプト): 型名からスクリプトを作って対象へ追加する。
    int32_t AddScriptComponent()
    {
        std::string type;
        if (!ScriptFactory::ResolveTypeName(Input(), type)) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        ScriptEntry entry;
        std::unique_ptr<Script> created = ScriptFactory::Create(type, entry.savedScriptId);
        auto* managed = runtime.FindAdapter(created.get());
        if (!managed) {
            return Finish(ManagedBridgeStatus::LOAD_FAILED);
        }
        created->SetContext(&scene, target);
        if (!runtime.BindOwner(*managed)) {
            return Finish(ManagedBridgeStatus::LOAD_FAILED);
        }
        const uint64_t instance = managed->InstanceId();
        auto* component = target->GetComponent<ScriptComponent>();
        if (!component) {
            component = &target->AddComponent<ScriptComponent>();
        }
        entry.script = std::move(created);
        component->scripts.push_back(std::move(entry));
        reply->integer = std::bit_cast<int64_t>(instance);
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief COMPONENT_REMOVE (スクリプト): 8 バイトの個体 ID で指したスクリプトを取り除く。
    int32_t RemoveScriptComponent()
    {
        if (request->op != ManagedBridgeOp::COMPONENT_REMOVE || request->inputBytes != 8) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        uint64_t instance = 0;
        size_t offset = 0;
        if (!managed_detail::Read(Input(), offset, instance)) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        reply->integer = 0;
        auto* component = target->GetComponent<ScriptComponent>();
        if (!component) {
            return Finish(ManagedBridgeStatus::OK);
        }
        for (ScriptEntry& entry : component->scripts) {
            auto* managed = runtime.FindAdapter(entry.script.get());
            if (!managed || managed->InstanceId() != instance || managed->Generation() != impl.loader.generation) {
                continue;
            }
            entry.m_pendingRemoval = true;
            managed->enabled = false;
            runtime.CancelOwned(*managed);
            reply->integer = 1;
            break;
        }
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief COMPONENT_READ / ADD / REMOVE: 保存 ID の照会、内蔵コンポーネント、スクリプトの追加・削除に振り分ける。
    int32_t HandleComponent()
    {
        if (request->op == ManagedBridgeOp::COMPONENT_READ && request->flags == 2) {
            return HasScriptEntry(target);
        }
        if (!target) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        if (request->index != UINT32_MAX) {
            return AccessBuiltinComponent();
        }
        if (request->op == ManagedBridgeOp::COMPONENT_ADD) {
            return AddScriptComponent();
        }
        return RemoveScriptComponent();
    }

    /// @brief SCRIPT_ENABLED_READ / WRITE: スクリプトの有効状態を読む、または書く。
    int32_t HandleScriptEnabled()
    {
        if (request->flags > 1 || request->index || request->inputBytes) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        for (const auto& item : impl.instances.adapters) {
            ManagedScriptAdapter* candidate = item.second;
            if (candidate->InstanceId() != std::bit_cast<uint64_t>(request->integer) || candidate->Generation() != impl.loader.generation) {
                continue;
            }
            if (!candidate->HasLiveContext() || candidate->m_scene != &scene) {
                return Finish(ManagedBridgeStatus::NOT_FOUND);
            }
            auto* component = candidate->m_gameObject->GetComponent<ScriptComponent>();
            if (!component) {
                return Finish(ManagedBridgeStatus::NOT_FOUND);
            }
            for (ScriptEntry& entry : component->scripts) {
                if (entry.script.get() != candidate) {
                    continue;
                }
                if (request->op == ManagedBridgeOp::SCRIPT_ENABLED_WRITE) {
                    if (entry.m_pendingRemoval) {
                        return Finish(ManagedBridgeStatus::NOT_FOUND);
                    }
                    candidate->enabled = request->flags != 0;
                    if (!candidate->enabled) {
                        runtime.CancelOwned(*candidate);
                    }
                }
                reply->integer = candidate->enabled && !entry.m_pendingRemoval ? 1 : 0;
                return Finish(ManagedBridgeStatus::OK);
            }
        }
        return Finish(ManagedBridgeStatus::NOT_FOUND);
    }

    /// @brief 見つけた (または生成した) オブジェクトを、トークンと GUID の並びへ符号化して返す。
    /// @param[in] objects 符号化するオブジェクト。
    int32_t EncodeObjects(const std::vector<GameObject*>& objects)
    {
        std::string encoded;
        managed_detail::Append(encoded, static_cast<uint32_t>(objects.size()));
        for (GameObject* object : objects) {
            if (object->instanceId.size() > MAX_GUID_BYTES) {
                return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            managed_detail::Append(encoded, impl.instances.RegisterObject(scene, *object));
            managed_detail::Append(encoded, static_cast<uint32_t>(object->instanceId.size()));
            encoded.append(object->instanceId);
        }
        reply->index = static_cast<uint32_t>(objects.size());
        reply->callId = scene.GetRenderSceneGeneration();
        return Output(encoded);
    }

    /// @brief SCENE_QUERY: 名前・タグ・部品の条件に合うオブジェクトを探す。
    int32_t HandleSceneQuery()
    {
        TextReader reader{Input()};
        std::string_view name;
        std::string_view tag;
        std::string_view part;
        if (request->flags > 1 || !reader.Text(name) || !reader.Text(tag) || !reader.Text(part) || reader.offset != reader.bytes.size()) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::vector<GameObject*> objects;
        const auto status = managed_detail::ManagedObjectControls::Query(scene, target, request->index, {name, tag, part, request->flags != 0}, objects);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        return EncodeObjects(objects);
    }

    /// @brief SCENE_SPAWN_MANY: 同じ参照から複数のオブジェクトを生成する。
    int32_t HandleSceneSpawnMany()
    {
        if (request->flags > 1 || request->integer) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const uint64_t required = 4ULL + static_cast<uint64_t>(request->index) * 76U;
        if (required > UINT32_MAX) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (request->outputCapacity < required || !request->output) {
            reply->outputBytes = static_cast<uint32_t>(required);
            return Finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        TextReader reader{Input()};
        std::string_view reference;
        if (!reader.Text(reference) || reader.bytes.size() - reader.offset != static_cast<size_t>(request->index) * 28U) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::vector<managed_detail::ManagedObjectLifecycle::SpawnPose> poses(request->index);
        for (auto& pose : poses) {
            for (float* value : {&pose.position.x, &pose.position.y, &pose.position.z, &pose.rotation.x, &pose.rotation.y, &pose.rotation.z, &pose.rotation.w}) {
                if (!managed_detail::Read(reader.bytes, reader.offset, *value)) {
                    return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
                }
            }
        }
        std::vector<GameObject*> objects;
        const auto status = managed_detail::ManagedObjectLifecycle::SpawnMany(scene, reference, request->flags != 0, poses, objects);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        return EncodeObjects(objects);
    }

    /// @brief SCENE_CREATE / SCENE_INSTANTIATE: オブジェクトを生成する。flags=1 なら入力の先頭に回転を持つ。
    int32_t HandleSceneCreate()
    {
        if (request->flags > 1 || request->index || request->integer) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        // 変更要求は再送しない。GUID の最大長より大きい出力を生成前に確保させる。
        if (!request->output || request->outputCapacity < 64) {
            reply->outputBytes = 64;
            return Finish(ManagedBridgeStatus::BUFFER_TOO_SMALL);
        }
        std::string_view input = Input();
        math::Vector3 position{request->x, request->y, request->z};
        math::Quaternion rotation = math::Quaternion::Identity();
        if (request->flags) {
            size_t offset = 0;
            if (!managed_detail::Read(input, offset, rotation.x) || !managed_detail::Read(input, offset, rotation.y)
                || !managed_detail::Read(input, offset, rotation.z) || !managed_detail::Read(input, offset, rotation.w)) {
                return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            input.remove_prefix(offset);
        }
        GameObject* created = nullptr;
        math::Vector3* poseOverride = request->flags ? &position : nullptr;
        math::Quaternion* rotationOverride = request->flags ? &rotation : nullptr;
        const auto status = request->op == ManagedBridgeOp::SCENE_CREATE
            ? managed_detail::ManagedObjectLifecycle::Create(scene, input, created, poseOverride, rotationOverride)
            : managed_detail::ManagedObjectLifecycle::Instantiate(scene, input, created, poseOverride, rotationOverride);
        return status == ManagedBridgeStatus::OK && created ? ObjectReply(*created) : Finish(status);
    }

    /// @brief SCENE_CAN_CREATE: 指定の個数のオブジェクトを生成できるかを返す。
    int32_t HandleSceneCanCreate()
    {
        if (request->flags || request->inputBytes || request->integer) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        reply->valueKind = ManagedValueKind::BOOL;
        reply->integer = scene.CanCreateGameObjects(request->index) ? 1 : 0;
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief OBJECT_DESTROY: オブジェクトを破棄する。
    int32_t HandleObjectDestroy()
    {
        if (request->flags || request->index || request->inputBytes) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        if (!target) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return Finish(managed_detail::ManagedObjectLifecycle::Destroy(scene, *target, request->x));
    }

    /// @brief PHYSICS_BODY_READ / WRITE / COMMAND: 物理ボディの読み書きとコマンド。
    int32_t HandlePhysicsBody()
    {
        return Finish(impl.bridges.physicsBridge.RunBody(*target, *request, *reply, scope.callback == ManagedCallback::FIXED_UPDATE));
    }

    /// @brief PHYSICS_WORLD_READ: 物理ワールドの設定を読む。
    int32_t HandlePhysicsWorld()
    {
        if (!Script::GetPhysicsWorld()) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return Finish(impl.bridges.physicsBridge.RunWorld(*Script::GetPhysicsWorld(), *request, *reply));
    }

    /// @brief 車輪の接触の要求を検証し、共通フィルター付きレイの問い合わせへ書き換える。
    /// @param[in,out] query 問い合わせの要求。車輪の寸法を渡す形に書き換える。
    /// @param[out] skip 車輪が無効で、接触を探さずに空の結果を返すべきなら true。
    ManagedBridgeStatus PrepareWheelContact(ManagedBridgeRequest& query, bool& skip) const
    {
        constexpr uint32_t FILTERED_RAY_BYTES = DIRECTION_BYTES + FILTER_HEADER_BYTES + sizeof(uint64_t);
        constexpr uint32_t WHEEL_KIND = static_cast<uint32_t>(ManagedNativeComponentKind::WHEEL_COLLIDER);
        if (request->flags || request->index || request->inputBytes != FILTERED_RAY_BYTES + sizeof(uint64_t)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!target || managed_detail::ManagedObjectControls::IsPendingComponentRemoval(*target, WHEEL_KIND)) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        const auto* wheel = target->GetComponent<WheelColliderComponent>();
        if (!wheel) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        uint64_t lifetime = 0;
        std::memcpy(&lifetime, request->input + FILTERED_RAY_BYTES, sizeof(lifetime));
        if (!lifetime || lifetime != scene.GetComponentLifetime<WheelColliderComponent>(target->GetID())) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        skip = !target->activeInHierarchy() || !wheel->enabled || !wheel->HasValidDimensions();
        query.op = ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED;
        query.inputBytes = FILTERED_RAY_BYTES;
        query.w = skip ? 0.0f : wheel->ContactDistance();
        return ManagedBridgeStatus::OK;
    }

    /// @brief フィルター付きの問い合わせから、除外するオブジェクトを読んで解決する。
    /// @param[in] query 問い合わせの要求。
    /// @param[out] ignored 除外するオブジェクト。指定が無ければ nullptr。
    ManagedBridgeStatus ResolveIgnoredObject(const ManagedBridgeRequest& query, GameObject*& ignored) const
    {
        // 向きと半径の直後から、レイヤー、トリガー、除外オブジェクトを読む。
        uint32_t optionsOffset = DIRECTION_BYTES;
        if (query.op == ManagedBridgeOp::PHYSICS_SPHERE_CAST_FILTERED) {
            optionsOffset += sizeof(float);
        } else if (query.op == ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED) {
            optionsOffset = 0;
        }
        if (query.inputBytes != optionsOffset + FILTER_HEADER_BYTES + sizeof(uint64_t)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        size_t ignoredIdOffset = optionsOffset + FILTER_HEADER_BYTES;
        uint64_t token = 0;
        if (!managed_detail::Read(std::string_view(query.input, query.inputBytes), ignoredIdOffset, token)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return ResolveOptionalObject(token, ignored);
    }

    /// @brief 物理の問い合わせの当たりを、オブジェクトのトークン・当たりの情報・GUID の並びへ符号化する。
    /// @param[in] hits 当たりの一覧。
    /// @param[in,out] bytes 符号化した結果を書き足す先。
    ManagedBridgeStatus EncodePhysicsHits(const std::vector<managed_detail::ManagedPhysicsHit>& hits, std::string& bytes) const
    {
        const bool overlapOnly = request->op == ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE || request->op == ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED;

        // 全体の長さは先に決まる。車輪のレイは 1 フレームに数百回来るので、書き足すたびの再確保を避ける。
        constexpr size_t HIT_VALUE_COUNT = 7;
        const size_t fixedBytes = sizeof(uint64_t) + (overlapOnly ? 0 : HIT_VALUE_COUNT * sizeof(float)) + sizeof(uint32_t);
        size_t byteCount = sizeof(uint32_t);
        for (const auto& hit : hits) {
            byteCount += fixedBytes + (hit.object ? hit.object->instanceId.size() : 0);
        }
        bytes.reserve(byteCount);

        managed_detail::Append(bytes, static_cast<uint32_t>(hits.size()));
        for (const auto& hit : hits) {
            if (!hit.object) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            managed_detail::Append(bytes, impl.instances.RegisterObject(scene, *hit.object));
            if (!overlapOnly) {
                const std::array<float, HIT_VALUE_COUNT> values{
                    hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance};
                managed_detail::Append(bytes, values);
            }
            managed_detail::Append(bytes, static_cast<uint32_t>(hit.object->instanceId.size()));
            bytes.append(hit.object->instanceId);
        }
        return ManagedBridgeStatus::OK;
    }

    /// @brief レイキャスト・球キャスト・オーバーラップ・車輪の接触の問い合わせ。結果は容量に収まらなければ一時転送へ回す。
    int32_t HandlePhysicsQuery()
    {
        if (HasBatchPhase()) {
            return Finish(impl.bridges.batchTransfers.ReadSnapshot(scene, *request, *reply));
        }
        if (!Script::GetPhysicsWorld()) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        ManagedBridgeRequest query = *request;
        bool skipWheelContact = false;
        if (request->op == ManagedBridgeOp::PHYSICS_WHEEL_CONTACT) {
            const auto wheelStatus = PrepareWheelContact(query, skipWheelContact);
            if (wheelStatus != ManagedBridgeStatus::OK) {
                return Finish(wheelStatus);
            }
        }
        GameObject* ignored = nullptr;
        if (query.op >= ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED && query.op <= ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED) {
            const auto ignoredStatus = ResolveIgnoredObject(query, ignored);
            if (ignoredStatus != ManagedBridgeStatus::OK) {
                return Finish(ignoredStatus);
            }
        }

        // 車輪のレイは 1 フレームに数百回来る。結果の置き場は、確保した容量を使い回す。
        auto& hits = impl.bridges.physicsHits;
        if (!skipWheelContact) {
            const auto status = impl.bridges.physicsBridge.Query(scene, *Script::GetPhysicsWorld(), query, hits, ignored);
            if (status != ManagedBridgeStatus::OK) {
                return Finish(status);
            }
        }
        std::string& bytes = impl.bridges.physicsReply;
        bytes.clear();
        const size_t hitCount = hits.size();
        const auto encodeStatus = hitCount > UINT32_MAX ? ManagedBridgeStatus::INVALID_ARGUMENT : EncodePhysicsHits(hits, bytes);
        // 当たりは個体を生ポインターで指す。符号化が済んだら、個体の削除をまたがないようにすぐ捨てる。
        hits.clear();
        if (encodeStatus != ManagedBridgeStatus::OK) {
            return Finish(encodeStatus);
        }
        reply->index = static_cast<uint32_t>(hitCount);
        reply->callId = scene.GetRenderSceneGeneration();
        if (bytes.size() > request->outputCapacity || (!bytes.empty() && !request->output)) {
            return OpenReadAndFinish(std::move(bytes), static_cast<uint32_t>(hitCount));
        }
        return Output(bytes);
    }

    /// @brief OBJECT_IS_ALIVE: 対象のオブジェクトが生きているかを返す。
    int32_t HandleObjectIsAlive()
    {
        reply->valueKind = ManagedValueKind::BOOL;
        reply->integer = target ? 1 : 0;
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief OBJECT_SELF: 呼び出し元のスクリプトが付いたオブジェクトを返す。
    int32_t HandleObjectSelf()
    {
        return ObjectReply(*adapter.m_gameObject);
    }

    /// @brief OBJECT_NAME: オブジェクトの名前を返す。
    int32_t HandleObjectName()
    {
        return Output(target->name);
    }

    /// @brief SCENE_FIND_NAME: 名前が一致するオブジェクトを 1 つだけ探す。複数あれば失敗にする。
    int32_t HandleSceneFindName()
    {
        const std::string_view name = Input();
        if (name.empty() || request->flags > 1) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        GameObject* match = nullptr;
        for (GameObject& object : scene.GameObjects()) {
            if (object.name != name || (!(request->flags & 1U) && !object.activeInHierarchy())) {
                continue;
            }
            if (match) {
                return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            match = &object;
        }
        return match ? ObjectReply(*match) : Finish(ManagedBridgeStatus::NOT_FOUND);
    }

    /// @brief 親の子から、名前が一致するものを 1 つだけ探す。複数あれば失敗にする。
    /// @param[in] parent 子を探す親。
    /// @param[in] name 探す名前。
    /// @param[out] match 見つけた子。
    ManagedBridgeStatus FindUniqueChild(GameObject& parent, std::string_view name, GameObject*& match) const
    {
        match = nullptr;
        for (int childIndex = 0; childIndex < parent.GetChildCount(); ++childIndex) {
            GameObject* child = parent.GetChild(childIndex);
            if (!child || child->name != name || (!(request->flags & 1U) && !child->activeInHierarchy())) {
                continue;
            }
            if (match) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            match = child;
        }
        return match ? ManagedBridgeStatus::OK : ManagedBridgeStatus::NOT_FOUND;
    }

    /// @brief FIND_CHILD_PATH: 階層パス (名前の列) をたどって子孫のオブジェクトを探す。
    int32_t HandleFindChildPath()
    {
        if (request->flags > 1) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view bytes = Input();
        size_t offset = 0;
        uint32_t count = 0;
        if (!managed_detail::Read(bytes, offset, count) || count == 0) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        // 各パス要素には、長さのフィールドと空でない名前が必要になる。
        constexpr size_t MIN_PATH_SEGMENT_BYTES = sizeof(uint32_t) + 1;
        if (count > (bytes.size() - offset) / MIN_PATH_SEGMENT_BYTES) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        GameObject* current = target;
        for (uint32_t index = 0; index < count; ++index) {
            uint32_t length = 0;
            if (!managed_detail::Read(bytes, offset, length) || !length || length > bytes.size() - offset) {
                return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
            }
            const std::string_view name = bytes.substr(offset, length);
            offset += length;
            const auto status = FindUniqueChild(*current, name, current);
            if (status != ManagedBridgeStatus::OK) {
                return Finish(status);
            }
        }
        if (offset != bytes.size()) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        return ObjectReply(*current);
    }

    /// @brief 対象の Managed スクリプトを、所属の接続だけを確定して取り出す。
    /// @param[in,out] entry 対象のスクリプトの要素。
    /// @return 接続できた Adapter。現世代でなければ、または接続できなければ nullptr。
    ManagedScriptAdapter* ConnectScriptEntry(ScriptEntry& entry) const
    {
        ManagedScriptAdapter* item = runtime.FindAdapter(entry.script.get());
        if (!item || item->Generation() != impl.loader.generation || entry.m_pendingRemoval) {
            return nullptr;
        }
        // inactive/未 Awake の個体も取得できる。所属の接続だけを確定し、callback と保存参照の再解決は行わない。
        if (item->m_scene != &scene || item->m_gameObject != target) {
            item->SetContext(&scene, target);
        }
        if (!item->HasLiveContext() && !runtime.BindOwner(*item)) {
            return nullptr;
        }
        return item->HasLiveContext() ? item : nullptr;
    }

    /// @brief MANAGED_COMPONENTS の flags=1: 個体 ID の一覧を、続きの位置つきで出力バッファへ書く。
    int32_t ListComponentPage()
    {
        if (request->inputBytes || !request->output || request->outputCapacity < 8 || request->outputCapacity > 1048576) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        auto* component = target->GetComponent<ScriptComponent>();
        const size_t size = component ? component->scripts.size() : 0;
        if (request->index > size) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        size_t cursor = request->index;
        uint32_t count = 0;
        const uint32_t capacity = request->outputCapacity / 8;
        while (cursor < size && count < capacity) {
            const ManagedScriptAdapter* item = ConnectScriptEntry(component->scripts[cursor++]);
            if (!item) {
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
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief MANAGED_COMPONENTS: 対象の Managed スクリプトの個体 ID の一覧を返す。
    int32_t HandleManagedComponents()
    {
        if (request->flags == 1) {
            return ListComponentPage();
        }
        if (request->flags || request->index || request->inputBytes) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::vector<uint64_t> instanceIds;
        if (auto* component = target->GetComponent<ScriptComponent>()) {
            for (auto& entry : component->scripts) {
                if (const ManagedScriptAdapter* item = ConnectScriptEntry(entry)) {
                    instanceIds.push_back(item->InstanceId());
                }
            }
        }
        std::string bytes;
        managed_detail::Append(bytes, static_cast<uint32_t>(instanceIds.size()));
        for (uint64_t instanceId : instanceIds) {
            managed_detail::Append(bytes, instanceId);
        }
        reply->index = static_cast<uint32_t>(instanceIds.size());
        return Output(bytes);
    }

    /// @brief TRANSFORM_READ: ローカルまたはワールドの位置を読む。
    int32_t HandleTransformRead()
    {
        if (request->index > static_cast<uint32_t>(ManagedTransformValue::WORLD_POSITION)) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const auto position = request->index == static_cast<uint32_t>(ManagedTransformValue::LOCAL_POSITION)
            ? target->transform.position : target->transform.worldPosition;
        reply->valueKind = ManagedValueKind::VECTOR3;
        reply->x = position.x;
        reply->y = position.y;
        reply->z = position.z;
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief 回転・拡縮・向き・Rotate・LookAt の単体操作。
    int32_t HandleTransformPose()
    {
        return Finish(impl.bridges.transformBatch.RunPose(*target, *request, *reply));
    }

    /// @brief TRANSFORM_WRITE_LOCAL / WRITE_WORLD / TRANSLATE_LOCAL: 位置の設定とローカル移動。
    int32_t HandleTransformPosition()
    {
        return Finish(impl.bridges.transformBatch.RunPosition(*target, *request));
    }

    /// @brief TIME: コールバックの種類に応じて、固定刻みかフレーム刻みの経過時間を返す。
    int32_t HandleTime()
    {
        const bool isContactCallback = scope.callback >= ManagedCallback::COLLISION_ENTER
            && scope.callback <= ManagedCallback::TRIGGER_EXIT;
        const bool usesFixedTime = scope.callback == ManagedCallback::FIXED_UPDATE || isContactCallback;
        const bool usesFrameTime = scope.callback == ManagedCallback::UPDATE || scope.callback == ManagedCallback::LATE_UPDATE;
        if (!usesFixedTime && !usesFrameTime) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        reply->valueKind = ManagedValueKind::FLOAT;
        reply->x = usesFixedTime ? ScriptProxyFor<ScriptTimeProxy>(adapter).FixedDeltaTime() : ScriptProxyFor<ScriptTimeProxy>(adapter).DeltaTime();
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief INPUT_KEY: キーの押下状態 (保持・押した瞬間・離した瞬間) を返す。
    int32_t HandleInputKey()
    {
        if (request->index > static_cast<uint32_t>(ManagedInputValue::UP) || request->integer < 0 || request->integer > 255) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const auto key = static_cast<input::KeyCode>(request->integer);
        auto&& inputProxy = ScriptProxyFor<ScriptInputProxy>(adapter);
        reply->valueKind = ManagedValueKind::BOOL;
        if (request->index == static_cast<uint32_t>(ManagedInputValue::HELD)) {
            reply->integer = inputProxy.GetKey(key);
        } else if (request->index == static_cast<uint32_t>(ManagedInputValue::DOWN)) {
            reply->integer = inputProxy.GetKeyDown(key);
        } else {
            reply->integer = inputProxy.GetKeyUp(key);
        }
        return Finish(ManagedBridgeStatus::OK);
    }

    /// @brief INPUT_VIBRATION: パッドの振動を要求する。
    int32_t HandleInputVibration()
    {
        return Finish(SetPadVibration(*request, ScriptProxyFor<ScriptInputProxy>(adapter)));
    }

    /// @brief INPUT_ACTION: 名前で指した入力アクションの値を読む。
    int32_t HandleInputAction()
    {
        if (request->flags) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        const std::string_view action = Input();
        const auto status = managed_detail::ManagedInputBridge::Read(action, request->index, *reply);
        if (status == ManagedBridgeStatus::NOT_FOUND) {
            const bool isAxis = request->index == static_cast<uint32_t>(ManagedInputValue::AXIS);
            impl.diagnostic = "Unknown input " + std::string(isAxis ? "axis" : "button") + " '" + std::string(action) + "'.";
        }
        return Finish(status);
    }

    /// @brief INPUT_QUERY: 入力を名前で問い合わせる。flags=1 は名前の一覧で、容量を超えれば一時転送へ回す。
    int32_t HandleInputQuery()
    {
        if (HasBatchPhase()) {
            return Finish(impl.bridges.batchTransfers.ReadSnapshot(scene, *request, *reply));
        }
        if (request->flags > 1 || (request->flags == 1 && (request->index < static_cast<uint32_t>(ManagedInputQuery::BUTTON_NAMES)
            || request->index > static_cast<uint32_t>(ManagedInputQuery::AXIS_NAMES) || request->inputBytes))) {
            return Finish(ManagedBridgeStatus::INVALID_ARGUMENT);
        }
        std::string names;
        const auto status = managed_detail::ManagedInputBridge::Query(Input(), request->index, *reply, names);
        if (status != ManagedBridgeStatus::OK) {
            return Finish(status);
        }
        if (request->flags == 1) {
            reply->callId = scene.GetRenderSceneGeneration();
            if (names.size() <= request->outputCapacity) {
                return Output(names);
            }
            return OpenReadAndFinish(std::move(names), reply->index);
        }
        return names.empty() ? Finish(status) : Output(names);
    }

    /// @brief 前提条件: Play モード以外では処理へ渡さず INVALID_SCOPE にする。
    static constexpr uint32_t NEEDS_PLAY = 1;
    /// @brief 前提条件: 要求の integer が指すオブジェクトが解決できなければ処理へ渡さず NOT_FOUND にする。
    static constexpr uint32_t NEEDS_TARGET = 2;

    /// @brief 連続した操作番号の範囲と、その処理・前提条件。
    struct Route {
        ManagedBridgeOp first; ///< 範囲の先頭の操作 (含む)。
        ManagedBridgeOp last; ///< 範囲の末尾の操作 (含む)。
        Handler handler; ///< 処理。
        uint32_t needs; ///< 処理へ渡す前に確かめる前提条件 (NEEDS_PLAY / NEEDS_TARGET の組み合わせ)。
    };

    /// @brief 操作番号で直接引く表の 1 要素。handler が nullptr なら未対応の操作。
    struct RouteEntry {
        Handler handler = nullptr; ///< 処理。
        uint32_t needs = 0; ///< 処理へ渡す前に確かめる前提条件。
    };

    /// @brief 操作番号の最大値 + 1。表の大きさ。
    static constexpr uint32_t ROUTE_TABLE_SIZE = static_cast<uint32_t>(ManagedBridgeOp::AI_CROWD_STEP) + 1;

    /// @brief 操作と処理の対応を、操作番号で引く表へ展開する。
    /// @note 表に無い操作 (DIAGNOSTIC を含む) は handler が nullptr のままで、Dispatch が UNSUPPORTED にする。
    static constexpr std::array<RouteEntry, ROUTE_TABLE_SIZE> BuildRouteTable()
    {
        using Op = ManagedBridgeOp;
        constexpr Route ROUTES[] = {
            // 解決・遅延・イベント・アセット。
            {Op::RESOLVE_GUID, Op::RESOLVE_GUID, &ScopedCall::HandleResolveGuid, 0},
            {Op::RESOLVE_COMPONENT_REFERENCE, Op::RESOLVE_COMPONENT_REFERENCE, &ScopedCall::HandleResolveComponentReference, 0},
            {Op::REGISTER_DELAY, Op::REGISTER_TWEEN, &ScopedCall::HandleRegisterJob, NEEDS_PLAY},
            {Op::CANCEL_JOB, Op::CANCEL_JOB, &ScopedCall::HandleCancelJob, NEEDS_PLAY},
            {Op::CANCEL_OWNER, Op::CANCEL_OWNER, &ScopedCall::HandleCancelOwner, NEEDS_PLAY},
            {Op::SUBSCRIBE_EVENT, Op::SUBSCRIBE_EVENT, &ScopedCall::HandleSubscribeEvent, NEEDS_PLAY},
            {Op::UNSUBSCRIBE_EVENT, Op::UNSUBSCRIBE_EVENT, &ScopedCall::HandleCancelJob, NEEDS_PLAY},
            {Op::PUBLISH_EVENT, Op::PUBLISH_EVENT, &ScopedCall::HandlePublishEvent, NEEDS_PLAY},
            {Op::READ_ASSET, Op::READ_ASSET, &ScopedCall::HandleReadAsset, 0},
            // 複数オブジェクトの一括要求と AI。
            {Op::OBJECTS_DESTROY, Op::OBJECTS_DESTROY, &ScopedCall::HandleObjectsDestroy, NEEDS_PLAY},
            {Op::OBJECTS_READ_WORLD_POSITIONS, Op::OBJECTS_TRANSLATE_WORLD, &ScopedCall::HandleObjectsWorldTransform, 0},
            {Op::AI_CROWD_STEP, Op::AI_CROWD_STEP, &ScopedCall::HandleAiCrowdStep, NEEDS_PLAY},
            // SERVICE_* と Collider・物理ボディの回転。
            {Op::SERVICE_ANIMATOR, Op::SERVICE_CHARACTER, &ScopedCall::HandleServicePacket, NEEDS_PLAY | NEEDS_TARGET},
            {Op::SERVICE_CURSOR, Op::SERVICE_RENDER, &ScopedCall::HandleServicePacket, NEEDS_TARGET},
            {Op::SERVICE_DISPLAY, Op::SERVICE_DISPLAY, &ScopedCall::HandleDisplay, 0},
            {Op::SERVICE_JOINT, Op::SERVICE_ASSETS, &ScopedCall::HandleServicePacket, NEEDS_TARGET},
            {Op::SERVICE_LINE, Op::SERVICE_INSTANCES, &ScopedCall::HandleServicePacket, NEEDS_TARGET},
            {Op::COLLIDER_READ, Op::PHYSICS_BODY_WRITE_ROTATION, &ScopedCall::HandleServicePacket, NEEDS_PLAY | NEEDS_TARGET},
            // オブジェクト・コンポーネント・スクリプト。
            {Op::OBJECTS_OWN, Op::OBJECTS_OWN, &ScopedCall::HandleObjectsOwn, 0},
            {Op::OBJECT_READ, Op::OBJECT_READ, &ScopedCall::HandleObjectRead, NEEDS_TARGET},
            {Op::OBJECT_WRITE, Op::OBJECT_WRITE, &ScopedCall::HandleObjectWrite, NEEDS_TARGET},
            {Op::OBJECT_SET_PARENT, Op::OBJECT_SET_PARENT, &ScopedCall::HandleObjectSetParent, 0},
            {Op::COMPONENT_READ, Op::COMPONENT_READ, &ScopedCall::HandleComponent, 0},
            {Op::COMPONENT_ADD, Op::COMPONENT_REMOVE, &ScopedCall::HandleComponent, NEEDS_PLAY},
            {Op::SCRIPT_ENABLED_READ, Op::SCRIPT_ENABLED_WRITE, &ScopedCall::HandleScriptEnabled, 0},
            // シーンの問い合わせ・オブジェクトの生成と破棄。
            {Op::SCENE_QUERY, Op::SCENE_QUERY, &ScopedCall::HandleSceneQuery, 0},
            {Op::SCENE_SPAWN_MANY, Op::SCENE_SPAWN_MANY, &ScopedCall::HandleSceneSpawnMany, NEEDS_PLAY},
            {Op::SCENE_CREATE, Op::SCENE_INSTANTIATE, &ScopedCall::HandleSceneCreate, NEEDS_PLAY},
            {Op::SCENE_CAN_CREATE, Op::SCENE_CAN_CREATE, &ScopedCall::HandleSceneCanCreate, NEEDS_PLAY},
            {Op::OBJECT_DESTROY, Op::OBJECT_DESTROY, &ScopedCall::HandleObjectDestroy, NEEDS_PLAY},
            // 物理。
            {Op::PHYSICS_BODY_READ, Op::PHYSICS_BODY_COMMAND, &ScopedCall::HandlePhysicsBody, NEEDS_PLAY | NEEDS_TARGET},
            {Op::PHYSICS_WORLD_READ, Op::PHYSICS_WORLD_READ, &ScopedCall::HandlePhysicsWorld, NEEDS_PLAY},
            {Op::PHYSICS_RAYCAST, Op::PHYSICS_SPHERE_CAST, &ScopedCall::HandlePhysicsQuery, NEEDS_PLAY},
            {Op::PHYSICS_RAYCAST_ALL, Op::PHYSICS_OVERLAP_SPHERE, &ScopedCall::HandlePhysicsQuery, NEEDS_PLAY},
            {Op::PHYSICS_RAYCAST_FILTERED, Op::PHYSICS_OVERLAP_SPHERE_FILTERED, &ScopedCall::HandlePhysicsQuery, NEEDS_PLAY},
            {Op::PHYSICS_WHEEL_CONTACT, Op::PHYSICS_WHEEL_CONTACT, &ScopedCall::HandlePhysicsQuery, NEEDS_PLAY},
            // オブジェクトの検索。
            {Op::OBJECT_IS_ALIVE, Op::OBJECT_IS_ALIVE, &ScopedCall::HandleObjectIsAlive, 0},
            {Op::OBJECT_SELF, Op::OBJECT_SELF, &ScopedCall::HandleObjectSelf, 0},
            {Op::OBJECT_NAME, Op::OBJECT_NAME, &ScopedCall::HandleObjectName, NEEDS_TARGET},
            {Op::SCENE_FIND_NAME, Op::SCENE_FIND_NAME, &ScopedCall::HandleSceneFindName, 0},
            {Op::FIND_CHILD_PATH, Op::FIND_CHILD_PATH, &ScopedCall::HandleFindChildPath, NEEDS_TARGET},
            {Op::MANAGED_COMPONENTS, Op::MANAGED_COMPONENTS, &ScopedCall::HandleManagedComponents, NEEDS_TARGET},
            // Transform。
            {Op::TRANSFORM_READ, Op::TRANSFORM_READ, &ScopedCall::HandleTransformRead, NEEDS_TARGET},
            {Op::TRANSFORM_READ_ROTATION, Op::TRANSFORM_LOOK_AT, &ScopedCall::HandleTransformPose, NEEDS_TARGET},
            {Op::TRANSFORM_WRITE_WORLD_ROTATION, Op::TRANSFORM_WRITE_WORLD_ROTATION, &ScopedCall::HandleTransformPose, NEEDS_TARGET},
            {Op::TRANSFORM_WRITE_LOCAL, Op::TRANSFORM_TRANSLATE_LOCAL, &ScopedCall::HandleTransformPosition, NEEDS_TARGET},
            // 時間と入力。
            {Op::TIME, Op::TIME, &ScopedCall::HandleTime, 0},
            {Op::INPUT_KEY, Op::INPUT_KEY, &ScopedCall::HandleInputKey, 0},
            {Op::INPUT_VIBRATION, Op::INPUT_VIBRATION, &ScopedCall::HandleInputVibration, 0},
            {Op::INPUT_ACTION, Op::INPUT_ACTION, &ScopedCall::HandleInputAction, 0},
            {Op::INPUT_QUERY, Op::INPUT_QUERY, &ScopedCall::HandleInputQuery, 0},
        };
        std::array<RouteEntry, ROUTE_TABLE_SIZE> table{};
        for (const Route& route : ROUTES) {
            for (uint32_t op = static_cast<uint32_t>(route.first); op <= static_cast<uint32_t>(route.last); ++op) {
                table[op] = RouteEntry{route.handler, route.needs};
            }
        }
        return table;
    }

    /// @brief 操作の表を引いて処理へ振り分ける。表に無い操作は UNSUPPORTED にする。
    int32_t Dispatch()
    {
        static constexpr std::array<RouteEntry, ROUTE_TABLE_SIZE> ROUTE_TABLE = BuildRouteTable();
        const uint32_t op = static_cast<uint32_t>(request->op);
        const RouteEntry route = op < ROUTE_TABLE_SIZE ? ROUTE_TABLE[op] : RouteEntry{};
        if (!route.handler) {
            return Finish(ManagedBridgeStatus::UNSUPPORTED);
        }
        if ((route.needs & NEEDS_PLAY) && !Script::IsInPlayMode()) {
            return Finish(ManagedBridgeStatus::INVALID_SCOPE);
        }
        if ((route.needs & NEEDS_TARGET) && !target) {
            return Finish(ManagedBridgeStatus::NOT_FOUND);
        }
        return (this->*route.handler)();
    }
};

int32_t ManagedScriptRuntime::Impl::NativeCall::RunScoped() const
{
    const auto& scope = impl.calls.scope;
    ManagedScriptAdapter* adapter = nullptr;
    auto status = CheckCallScope(scope);
    if (status == ManagedBridgeStatus::OK) {
        status = FindOwnerAdapter(adapter);
    }
    if (status != ManagedBridgeStatus::OK) {
        return Finish(status);
    }
    ScopedCall call(*this, *adapter, scope);
    return call.Dispatch();
}

int32_t __cdecl ManagedScriptRuntime::NativeDispatch(const ManagedBridgeRequest* request, ManagedBridgeReply* reply)
{
    // 応答先が有効な場合だけ状態コードを応答に書き込める。
    if (!request || !reply) {
        return static_cast<int32_t>(ManagedBridgeStatus::INVALID_ARGUMENT);
    }
    *reply = {};
    auto& runtime = Instance();
    const Impl::NativeCall call{runtime, *runtime.m_impl, request, reply};
    return call.Run();
}

}
