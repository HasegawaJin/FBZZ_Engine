/// @file    ManagedScriptAdapter.cpp
/// @brief   managed Script の lifecycle と primitive 反射の native 転送。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scene.hpp>
#include "../Interop/ManagedFieldCodec.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <Engine/Scene/Rendering/ScriptDebugDraw.hpp>

namespace fbzz::scene {
namespace {
std::string AuthoringInput(std::string_view fields, const std::vector<std::string>& rebindReferences)
{
    std::string result = "{\"fields\":";
    result.append(fields);
    result.append(",\"rebind\":[");
    constexpr char hexadecimal[] = "0123456789abcdef";
    bool first = true;
    for (const std::string& path : rebindReferences) {
        if (!first) {
            result.push_back(',');
        }
        first = false;
        result.push_back('"');
        for (unsigned char value : path) {
            if (value == '"' || value == '\\') {
                result.push_back('\\');
                result.push_back(static_cast<char>(value));
            } else if (value < 32) {
                result.append("\\u00");
                result.push_back(hexadecimal[value >> 4]);
                result.push_back(hexadecimal[value & 15]);
            } else {
                result.push_back(static_cast<char>(value));
            }
        }
        result.push_back('"');
    }
    result.append("]}");
    return result;
}

/// @return 配列を復元できない場合は false。元の転送データと変更フラグを保つ。
template<class T>
bool ReflectList(IReflector& reflector, const char* name, std::string& text, bool& changed)
{
    std::vector<T> values;
    if (!managed_detail::DecodeArray(text, values)) {
        return false;
    }
    reflector.ListField(name, values);
    std::string edited = managed_detail::EncodeArray(values);
    changed = edited != text;
    text = std::move(edited);
    return true;
}

bool ReflectPrimitiveList(ManagedValueKind kind, IReflector& reflector, const char* name,
    std::string& text, bool& changed)
{
    switch (kind) {
    case ManagedValueKind::FLOAT_ARRAY:
        return ReflectList<float>(reflector, name, text, changed);
    case ManagedValueKind::INT_ARRAY:
        return ReflectList<int>(reflector, name, text, changed);
    case ManagedValueKind::BOOL_ARRAY:
        return ReflectList<bool>(reflector, name, text, changed);
    case ManagedValueKind::STRING_ARRAY:
        return ReflectList<std::string>(reflector, name, text, changed);
    case ManagedValueKind::VECTOR3_ARRAY:
        return ReflectList<math::Vector3>(reflector, name, text, changed);
    default:
        return false;
    }
}

/// @brief 1 つの managed フィールドを Reflector へ流すときの文脈。
struct FieldReflection {
    ManagedScriptRuntime& runtime; ///< 識別子の問い合わせと参照の解決に使うランタイム。
    ManagedScriptAdapter& adapter; ///< 参照を解決する所有者のアダプター。
    IReflector& reflector; ///< 値を流す先。
    const ManagedFieldDescriptor& field; ///< 反射するフィールドの定義。
    const ManagedBridgeRequest& request; ///< READ_FIELD の要求。識別子の問い合わせの元にする。
    ManagedBridgeReply& value; ///< Host が返した現在値。編集結果を書き戻す。
    std::string& text; ///< 文字列表現の値。編集結果を書き戻す。
    bool changed = false; ///< Reflector で値が変わったか。
};

/// @brief 範囲の下限を、int の範囲へ収めて切り上げる。
int CeilToIntRange(float bound)
{
    return static_cast<int>(std::ceil(std::clamp(static_cast<double>(bound),
        static_cast<double>(std::numeric_limits<int>::min()), static_cast<double>(std::numeric_limits<int>::max()))));
}

/// @brief 範囲の上限を、int の範囲へ収めて切り捨てる。
int FloorToIntRange(float bound)
{
    return static_cast<int>(std::floor(std::clamp(static_cast<double>(bound),
        static_cast<double>(std::numeric_limits<int>::min()), static_cast<double>(std::numeric_limits<int>::max()))));
}

/// @brief 反射の処理が返す失敗理由の一覧。nullptr は成功。
namespace reflect_error {
constexpr const char* STRUCTURED_INVALID = "Structured reference payload is invalid.";
constexpr const char* STRUCTURED_IDENTITIES = "Structured reference identities could not be read.";
constexpr const char* STRUCTURED_REFERENCES = "Structured references could not be preserved.";
constexpr const char* ARRAY_INVALID = "Array payload is invalid.";
constexpr const char* ARRAY_IDENTITIES = "Array reference identities could not be read.";
constexpr const char* UNSUPPORTED = "Setting codec is unsupported.";
}

/// @brief float を Reflector で編集する (範囲指定があればスライダー)。
const char* ReflectFloatField(FieldReflection& f)
{
    float edited = f.value.x;
    if (f.field.flags & kManagedFieldRange) {
        f.reflector.FloatRange(f.field.name.c_str(), edited, f.field.minimum, f.field.maximum);
    } else {
        f.reflector.Field(f.field.name.c_str(), edited);
    }
    f.changed = edited != f.value.x;
    f.value.x = edited;
    return nullptr;
}

/// @brief int を Reflector で編集する (範囲指定があれば int の範囲へ収めたスライダー)。
const char* ReflectIntField(FieldReflection& f)
{
    int edited = static_cast<int>(f.value.integer);
    if (f.field.flags & kManagedFieldRange) {
        f.reflector.IntRange(f.field.name.c_str(), edited, CeilToIntRange(f.field.minimum), FloorToIntRange(f.field.maximum));
    } else {
        f.reflector.Field(f.field.name.c_str(), edited);
    }
    f.changed = edited != f.value.integer;
    f.value.integer = edited;
    return nullptr;
}

/// @brief bool を Reflector で編集する。
const char* ReflectBoolField(FieldReflection& f)
{
    bool edited = f.value.integer != 0;
    f.reflector.Field(f.field.name.c_str(), edited);
    f.changed = edited != (f.value.integer != 0);
    f.value.integer = edited ? 1 : 0;
    return nullptr;
}

/// @brief 文字列を Reflector で編集する。
const char* ReflectStringField(FieldReflection& f)
{
    const std::string previous = f.text;
    f.reflector.Field(f.field.name.c_str(), f.text);
    f.changed = f.text != previous;
    return nullptr;
}

/// @brief Vector3 を Reflector で編集する。
const char* ReflectVector3Field(FieldReflection& f)
{
    math::Vector3 edited{f.value.x, f.value.y, f.value.z};
    f.reflector.Field(f.field.name.c_str(), edited);
    f.changed = edited.x != f.value.x || edited.y != f.value.y || edited.z != f.value.z;
    f.value.x = edited.x;
    f.value.y = edited.y;
    f.value.z = edited.z;
    return nullptr;
}

/// @brief Quaternion を Reflector で編集する。
const char* ReflectQuaternionField(FieldReflection& f)
{
    math::Quaternion edited{f.value.x, f.value.y, f.value.z, f.value.w};
    f.reflector.Field(f.field.name.c_str(), edited);
    f.changed = edited.x != f.value.x || edited.y != f.value.y || edited.z != f.value.z || edited.w != f.value.w;
    f.value.x = edited.x;
    f.value.y = edited.y;
    f.value.z = edited.z;
    f.value.w = edited.w;
    return nullptr;
}

/// @brief フィールドに含まれるオブジェクト参照の実行時 ID の一覧を、Managed 側へ問い合わせる。
/// @param[in] f 反射の文脈。
/// @param[in] maximumElements 受け付ける要素数の上限。
/// @param[out] objectIds 取得した実行時 ID。
/// @return 取得して復号できたら true。
bool QueryObjectIds(const FieldReflection& f, uint32_t maximumElements, std::vector<uint64_t>& objectIds)
{
    ManagedBridgeRequest identitiesRequest = f.request;
    identitiesRequest.flags = 1;
    ManagedBridgeReply identitiesReply;
    std::string identities;
    return f.runtime.Dispatch(identitiesRequest, identitiesReply, &identities)
        && managed_detail::DecodeArray(identities, objectIds, maximumElements);
}

/// @brief 構造体を JSON として扱う。含まれるオブジェクト参照の識別子を Managed 側へ問い合わせ、Reflector で編集してから参照を解決する。
const char* ReflectStructuredField(FieldReflection& f)
{
    managed_detail::StructuredValue edited{f.text};
    if (!edited.Valid()) {
        return reflect_error::STRUCTURED_INVALID;
    }
    // 構造体に含まれるオブジェクト参照の識別子を、マネージド側へ問い合わせる。
    std::vector<uint64_t> objectIds;
    if (!QueryObjectIds(f, managed_detail::kMaximumStructuredElements, objectIds) || objectIds.size() != edited.objectReferences.size()) {
        return reflect_error::STRUCTURED_IDENTITIES;
    }
    // 識別子を解決して、編集中の構造体へ結び付ける。
    for (size_t index = 0; index < objectIds.size(); ++index) {
        f.runtime.ResolveObjectId(f.adapter, objectIds[index], edited.objectReferences[index]);
    }
    f.reflector.ObjectField(f.field.name.c_str(), edited);
    if (!edited.ApplyReferences()) {
        return reflect_error::STRUCTURED_REFERENCES;
    }
    f.changed = edited.json != f.text || f.reflector.ResolveObjectReferences();
    f.text = std::move(edited.json);
    return nullptr;
}

/// @brief アセット参照を、パスの文字列として反射する。
const char* ReflectAssetReferenceField(FieldReflection& f)
{
    DataAssetRef reference{f.text};
    f.reflector.Field(f.field.name.c_str(), reference);
    f.changed = reference.path != f.text;
    f.text = std::move(reference.path);
    return nullptr;
}

/// @brief GameObject 参照を、識別子を解決して GUID として反射する。必須なら、未設定を報告する。
const char* ReflectGameObjectField(FieldReflection& f)
{
    ScriptObjectReference reference{f.text, EntityID::INVALID};
    f.runtime.ResolveObjectId(f.adapter, std::bit_cast<uint64_t>(f.value.integer), reference);
    const std::string before = reference.guid;
    f.reflector.ObjectReferenceField(f.field.name.c_str(), reference);
    f.changed = before != reference.guid || f.reflector.ResolveObjectReferences();
    f.text = std::move(reference.guid);
    f.value.flags = f.text.empty() ? kManagedNullValue : 0;
    if (f.field.flags & kManagedFieldRequired) {
        f.reflector.RequireReference(f.field.name.c_str(), EntityRef{reference.id}, "");
    }
    return nullptr;
}

/// @brief 配列を、要素の種類に合わせて反射する。
const char* ReflectArrayField(FieldReflection& f)
{
    if (!ReflectPrimitiveList(f.field.kind, f.reflector, f.field.name.c_str(), f.text, f.changed)) {
        return reflect_error::ARRAY_INVALID;
    }
    return nullptr;
}

/// @brief オブジェクト参照の配列も同様に、識別子を問い合わせてから Reflector で編集し、参照を解決する。
const char* ReflectGameObjectArrayField(FieldReflection& f)
{
    std::vector<ScriptObjectReference> values;
    if (!managed_detail::DecodeArray(f.text, values)) {
        return reflect_error::ARRAY_INVALID;
    }
    std::vector<uint64_t> objectIds;
    if (!QueryObjectIds(f, managed_detail::kMaximumArrayElements, objectIds) || objectIds.size() != values.size()) {
        return reflect_error::ARRAY_IDENTITIES;
    }
    for (size_t index = 0; index < values.size(); ++index) {
        f.runtime.ResolveObjectId(f.adapter, objectIds[index], values[index]);
    }
    f.reflector.ObjectReferenceListField(f.field.name.c_str(), values);
    const std::string edited = managed_detail::EncodeArray(values);
    f.changed = edited != f.text || f.reflector.ResolveObjectReferences();
    f.text = edited;
    if (f.field.flags & kManagedFieldRequired) {
        if (values.empty()) {
            f.reflector.RequireReference(f.field.name.c_str(), EntityRef{}, "");
        }
        for (const auto& reference : values) {
            f.reflector.RequireReference(f.field.name.c_str(), EntityRef{reference.id}, "");
        }
    }
    return nullptr;
}

/// @brief 値の種類ごとに Reflector へ渡して編集し、変わったかを f.changed へ記録する。
/// @param[in,out] f 反射の文脈。
/// @return 失敗の理由。成功なら nullptr。
const char* ReflectFieldValue(FieldReflection& f)
{
    switch (f.field.kind) {
    case ManagedValueKind::FLOAT:
        return ReflectFloatField(f);
    case ManagedValueKind::INT:
        return ReflectIntField(f);
    case ManagedValueKind::BOOL:
        return ReflectBoolField(f);
    case ManagedValueKind::STRING:
        return ReflectStringField(f);
    case ManagedValueKind::VECTOR3:
        return ReflectVector3Field(f);
    case ManagedValueKind::QUATERNION:
        return ReflectQuaternionField(f);
    case ManagedValueKind::STRUCTURED:
        return ReflectStructuredField(f);
    case ManagedValueKind::ASSET_REFERENCE:
        return ReflectAssetReferenceField(f);
    case ManagedValueKind::GAME_OBJECT:
        return ReflectGameObjectField(f);
    case ManagedValueKind::FLOAT_ARRAY:
    case ManagedValueKind::INT_ARRAY:
    case ManagedValueKind::BOOL_ARRAY:
    case ManagedValueKind::STRING_ARRAY:
    case ManagedValueKind::VECTOR3_ARRAY:
        return ReflectArrayField(f);
    case ManagedValueKind::GAME_OBJECT_ARRAY:
        return ReflectGameObjectArrayField(f);
    default:
        return reflect_error::UNSUPPORTED;
    }
}

/// @brief Reflector へフィールドの表示条件 (可視・読み取り専用・範囲) を伝える。
/// @param[in,out] reflector 伝える先。
/// @param[in] field フィールドの定義。
/// @param[in] readOnly 読み取り専用にするか。
void BeginReflectedField(IReflector& reflector, const ManagedFieldDescriptor& field, bool readOnly)
{
    reflector.BeginField(field.name.c_str(), field.label.c_str());
    reflector.SetFieldVisible(!(field.flags & kManagedFieldHidden));
    reflector.SetFieldReadOnly(readOnly);
    reflector.SetPreviousFieldKeys(field.previousKeys);
    if (field.flags & kManagedFieldRange) {
        reflector.SetFieldMin(field.minimum);
        reflector.SetFieldMax(field.maximum);
    }
}

/// @brief 編集した値を Managed 側へ書き戻す。
/// @param[in,out] f 反射の文脈。
void WriteReflectedField(FieldReflection& f)
{
    ManagedBridgeRequest request = f.request;
    request.op = ManagedBridgeOp::WRITE_FIELD;
    request.index = static_cast<uint32_t>(f.field.kind);
    request.integer = f.value.integer;
    request.x = f.value.x;
    request.y = f.value.y;
    request.z = f.value.z;
    request.w = f.value.w;
    request.flags = f.value.flags & kManagedNullValue;
    std::string input = f.field.name;
    const ManagedValueKind kind = f.field.kind;
    if (kind == ManagedValueKind::STRING || kind == ManagedValueKind::GAME_OBJECT || kind == ManagedValueKind::STRUCTURED
        || kind == ManagedValueKind::ASSET_REFERENCE || managed_detail::IsArray(kind)) {
        input.push_back('\0');
        input.append(f.text);
    }
    request.input = input.data();
    request.inputBytes = static_cast<uint32_t>(input.size());
    ManagedBridgeReply reply;
    f.runtime.DispatchPrepared(f.adapter, request, reply);
}
} // namespace

ManagedScriptAdapter::ManagedScriptAdapter(ManagedScriptRuntime& runtime, ManagedScriptIdentity identity)
    : m_runtime(runtime), m_typeName(std::move(identity.typeName)), m_savedScriptId(std::move(identity.savedScriptId)), m_generation(identity.generation),
      m_instanceId(identity.instanceId), m_ownerId(identity.ownerId), m_executeAlways(identity.executeAlways)
{
    m_referenceBirth = InspectionId();
}

ManagedScriptAdapter::~ManagedScriptAdapter()
{
    m_runtime.CancelOwned(*this);
    m_runtime.Release(*this);
}

bool ManagedScriptAdapter::HasLiveContext() const
{
    return m_scene && m_boundScene == m_scene && m_boundObject == m_gameObject && m_contextSceneGeneration
        && m_scene->GetRenderSceneGeneration() == m_contextSceneGeneration
        && m_scene->GetGameObject(m_contextEntity) == m_gameObject;
}

bool ManagedScriptAdapter::RefreshOwnerBinding()
{
    return m_runtime.BindOwner(*this);
}

bool ManagedScriptAdapter::ValidateSettingsJson(std::string_view json, SettingsValidationPurpose purpose,
    const std::vector<std::string>& rebindReferences)
{
    if (purpose != SettingsValidationPurpose::AUTHORING && !rebindReferences.empty()) {
        return false;
    }
    const std::string authoring = purpose == SettingsValidationPurpose::AUTHORING ? AuthoringInput(json, rebindReferences) : std::string{};
    if (purpose == SettingsValidationPurpose::AUTHORING) {
        json = authoring;
    }
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::VALIDATE_FIELDS;
    request.flags = static_cast<uint32_t>(purpose);
    request.input = json.data();
    request.inputBytes = static_cast<uint32_t>(json.size());
    ManagedBridgeReply reply;
    return m_runtime.DispatchPrepared(*this, request, reply);
}

bool ManagedScriptAdapter::ValidateReferences()
{
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::VALIDATE_REFERENCES;
    ManagedBridgeReply reply;
    return m_runtime.DispatchPrepared(*this, request, reply);
}

bool ManagedScriptAdapter::ResolveSavedComponentReferences()
{
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::RESOLVE_SAVED_COMPONENT_REFERENCES;
    ManagedBridgeReply reply;
    return m_runtime.DispatchPrepared(*this, request, reply);
}

void ManagedScriptAdapter::Invoke(ManagedCallback callback)
{
    if (callback == ManagedCallback::CONNECT && m_connectionsActive) {
        return;
    }
    if (!m_runtime.Invoke(*this, callback)) {
        RecordFault();
    } else if (callback == ManagedCallback::CONNECT) {
        m_connectionsActive = true;
    }
}

void ManagedScriptAdapter::InvokeCollision(ManagedCallback callback, const CollisionInfo& collision)
{
    if (!m_runtime.InvokeCollision(*this, callback, collision)) {
        RecordFault();
    }
}

void ManagedScriptAdapter::RecordFault()
{
    if (m_faultDiagnostic.empty()) {
        m_faultDiagnostic = m_runtime.LastDiagnostic();
        if (m_faultDiagnostic.empty()) {
            m_faultDiagnostic = "Managed callback could not execute in its current lifetime or scope.";
        }
    }
    if (m_faultDiagnostic.find("CS_REQUIRED_COMPONENT") != std::string::npos) {
        BlockForMissingRequirements();
    } else {
        m_runtimeFaulted = true;
        enabled = false;
    }
    m_runtime.CancelOwned(*this);
}

void ManagedScriptAdapter::OnDrawGizmos()
{
    std::vector<ScriptDebugDrawCommand> commands;
    if (!m_runtime.CaptureGizmos(*this, false, commands)) {
        return;
    }
    for (const auto& command : commands) {
        gizmo.SetDepthTest(command.depthTest);
        if (command.type == ScriptDebugDrawType::Line) {
            gizmo.DrawLine(command.a, command.b, command.color);
        } else if (command.type == ScriptDebugDrawType::Sphere) {
            gizmo.DrawSphere(command.a, command.radius, command.color);
        } else if (command.type == ScriptDebugDrawType::Box) {
            gizmo.DrawBox(command.a, command.halfExtents, command.color);
        }
    }
    gizmo.SetDepthTest(false);
}

void ManagedScriptAdapter::OnDrawGizmosSelected()
{
    std::vector<ScriptDebugDrawCommand> commands;
    if (!m_runtime.CaptureGizmos(*this, true, commands)) {
        return;
    }
    for (const auto& command : commands) {
        gizmo.SetDepthTest(command.depthTest);
        if (command.type == ScriptDebugDrawType::Line) {
            gizmo.DrawLine(command.a, command.b, command.color);
        } else if (command.type == ScriptDebugDrawType::Sphere) {
            gizmo.DrawSphere(command.a, command.radius, command.color);
        } else if (command.type == ScriptDebugDrawType::Box) {
            gizmo.DrawBox(command.a, command.halfExtents, command.color);
        }
    }
    gizmo.SetDepthTest(false);
}

void ManagedScriptAdapter::OnAwake()
{
    Invoke(ManagedCallback::AWAKE);
    if (!m_runtimeFaulted && !RequirementsBlocked()) {
        m_managedAwoken = true;
    }
}
void ManagedScriptAdapter::OnStart()
{
    Invoke(ManagedCallback::START);
    if (!m_runtimeFaulted && !RequirementsBlocked()) {
        m_managedStarted = true;
        if (enabled) {
            Invoke(ManagedCallback::CONNECT);
        }
    }
}
void ManagedScriptAdapter::OnEnable()
{
    Invoke(ManagedCallback::ENABLE);
    if (m_managedStarted && !m_runtimeFaulted && !m_connectionsActive) {
        Invoke(ManagedCallback::CONNECT);
    }
}
void ManagedScriptAdapter::OnDisable()
{
    Invoke(ManagedCallback::DISABLE);
    m_runtime.CancelOwned(*this);
}
void ManagedScriptAdapter::OnUpdate()
{
    Invoke(ManagedCallback::UPDATE);
}
void ManagedScriptAdapter::OnFixedUpdate()
{
    Invoke(ManagedCallback::FIXED_UPDATE);
}
void ManagedScriptAdapter::OnLateUpdate()
{
    Invoke(ManagedCallback::LATE_UPDATE);
}
void ManagedScriptAdapter::OnDestroy()
{
    m_runtime.CancelOwned(*this);
    Invoke(ManagedCallback::DESTROY);
    m_managedAwoken = false;
    m_managedStarted = false;
}
void ManagedScriptAdapter::Reset()
{
    Invoke(ManagedCallback::RESET);
}
void ManagedScriptAdapter::OnValidate()
{
    Invoke(ManagedCallback::VALIDATE);
}
void ManagedScriptAdapter::OnBeforeSerialize()
{
    Invoke(ManagedCallback::BEFORE_SERIALIZE);
}
void ManagedScriptAdapter::OnAfterDeserialize()
{
    Invoke(ManagedCallback::AFTER_DESERIALIZE);
}
void ManagedScriptAdapter::OnCollisionEnter(const CollisionInfo& collision)
{
    InvokeCollision(ManagedCallback::COLLISION_ENTER, collision);
}
void ManagedScriptAdapter::OnCollisionStay(const CollisionInfo& collision)
{
    InvokeCollision(ManagedCallback::COLLISION_STAY, collision);
}
void ManagedScriptAdapter::OnCollisionExit(const CollisionInfo& collision)
{
    InvokeCollision(ManagedCallback::COLLISION_EXIT, collision);
}
void ManagedScriptAdapter::OnTriggerEnter(const CollisionInfo& collision)
{
    InvokeCollision(ManagedCallback::TRIGGER_ENTER, collision);
}
void ManagedScriptAdapter::OnTriggerStay(const CollisionInfo& collision)
{
    InvokeCollision(ManagedCallback::TRIGGER_STAY, collision);
}
void ManagedScriptAdapter::OnTriggerExit(const CollisionInfo& collision)
{
    InvokeCollision(ManagedCallback::TRIGGER_EXIT, collision);
}

void ManagedScriptAdapter::OnAnimationEvent(const AnimationEventInfo& info)
{
    if (Script::IsInPlayMode() && !m_runtime.InvokeAnimationEvent(*this, info)) {
        RecordFault();
    }
}
void ManagedScriptAdapter::OnAnimatorMove(const RootMotionInfo& info)
{
    if (Script::IsInPlayMode() && !m_runtime.InvokeAnimatorMove(*this, info)) {
        RecordFault();
    }
}
void ManagedScriptAdapter::OnSequenceEvent(const SequenceEventInfo& info)
{
    if (Script::IsInPlayMode() && !m_runtime.InvokeSequenceEvent(*this, info)) {
        RecordFault();
    }
}
void ManagedScriptAdapter::OnSequenceFinished(const char* sequenceName)
{
    if (Script::IsInPlayMode() && !m_runtime.InvokeSequenceFinished(*this, sequenceName ? sequenceName : "")) {
        RecordFault();
    }
}
void ManagedScriptAdapter::OnNavMeshDestinationReached()
{
    if (Script::IsInPlayMode()) {
        Invoke(ManagedCallback::NAV_DESTINATION_REACHED);
    }
}
void ManagedScriptAdapter::OnNavMeshPathFailed()
{
    if (Script::IsInPlayMode()) {
        Invoke(ManagedCallback::NAV_PATH_FAILED);
    }
}
void ManagedScriptAdapter::OnNavMeshTargetSpotted()
{
    if (Script::IsInPlayMode()) {
        Invoke(ManagedCallback::NAV_TARGET_SPOTTED);
    }
}
void ManagedScriptAdapter::OnNavMeshTargetLost()
{
    if (Script::IsInPlayMode()) {
        Invoke(ManagedCallback::NAV_TARGET_LOST);
    }
}

bool ManagedScriptAdapter::InitializeFields()
{
    std::vector<ManagedFieldDescriptor> fields;
    for (uint32_t index = 0;; ++index) {
        ManagedBridgeRequest request;
        request.op = ManagedBridgeOp::GET_FIELD;
        request.generation = m_generation;
        request.instanceId = m_instanceId;
        request.index = index;
        ManagedBridgeReply reply;
        std::string name;
        if (!m_runtime.Dispatch(request, reply, &name)) {
            if (reply.status == ManagedBridgeStatus::NOT_FOUND && index == 0) {
                break;
            }
            return false;
        }
        ManagedFieldDescriptor field;
        field.name = std::move(name);
        field.kind = reply.valueKind;
        field.flags = reply.flags;
        field.minimum = reply.x;
        field.maximum = reply.y;
        if (field.flags & kManagedFieldRange) {
            if (!std::isfinite(field.minimum) || !std::isfinite(field.maximum) || field.minimum > field.maximum) {
                return false;
            }
        }
        request.flags = 1;
        ManagedBridgeReply labelReply;
        if (!m_runtime.Dispatch(request, labelReply, &field.label)) {
            return false;
        }
        request.flags = 2;
        if (!m_runtime.Dispatch(request, labelReply, &field.schemaJson)) {
            return false;
        }
        request.flags = 3;
        std::string keys;
        if (!m_runtime.Dispatch(request, labelReply, &keys) || !managed_detail::DecodeArray(keys, field.previousKeys)) {
            return false;
        }
        fields.push_back(std::move(field));
        if (index + 1 >= reply.index) {
            break;
        }
    }
    m_fields = std::move(fields);
    return true;
}

bool ManagedScriptAdapter::CaptureFields(std::vector<ManagedFieldValue>& fields, bool includeReloadState)
{
    fields.clear();
    for (const auto& field : m_fields) {
        if (!(field.flags & kManagedFieldSetting)
            && !(includeReloadState && (field.flags & kManagedFieldReloadState))) {
            continue;
        }
        ManagedBridgeRequest request;
        request.op = ManagedBridgeOp::READ_FIELD;
        request.generation = m_generation;
        request.instanceId = m_instanceId;
        request.input = field.name.data();
        request.inputBytes = static_cast<uint32_t>(field.name.size());
        ManagedFieldValue value;
        value.name = field.name;
        if (!m_runtime.Dispatch(request, value.value, &value.text)) {
            return false;
        }
        fields.push_back(std::move(value));
    }
    return true;
}

bool ManagedScriptAdapter::ReadSettingsSnapshot(std::string& json)
{
    if (!RefreshOwnerBinding()) {
        return false;
    }
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::GET_SETTINGS_SNAPSHOT;
    request.generation = m_generation;
    request.instanceId = m_instanceId;
    ManagedBridgeReply reply;
    return m_runtime.Dispatch(request, reply, &json);
}

bool ManagedScriptAdapter::ReadSettingsPage(std::string_view path, uint64_t start, uint32_t count, std::string& json)
{
    if (!RefreshOwnerBinding()) {
        return false;
    }
    std::string escaped;
    constexpr char HEX[] = "0123456789abcdef";
    for (const char character : path) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 32) {
            escaped += "\\u00";
            escaped += HEX[byte >> 4];
            escaped += HEX[byte & 15];
            continue;
        }
        if (character == '"' || character == '\\') {
            escaped += '\\';
        }
        escaped += character;
    }
    const std::string input = "{\"path\":\"" + escaped + "\",\"start\":" + std::to_string(start)
        + ",\"count\":" + std::to_string(count) + ",\"packetBytes\":65536}";
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::READ_SETTINGS_PAGE;
    request.generation = m_generation;
    request.instanceId = m_instanceId;
    request.input = input.data();
    request.inputBytes = static_cast<uint32_t>(input.size());
    ManagedBridgeReply reply;
    return m_runtime.Dispatch(request, reply, &json);
}
bool ManagedScriptAdapter::OpenSettingsEdit(uint64_t& sessionId, std::string& revision)
{
    if (!RefreshOwnerBinding()) {
        return false;
    }
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::OPEN_SETTINGS_EDIT;
    request.generation = m_generation;
    request.instanceId = m_instanceId;
    ManagedBridgeReply reply;
    if (!m_runtime.Dispatch(request, reply, &revision)) {
        return false;
    }
    sessionId = std::bit_cast<uint64_t>(reply.integer);
    return sessionId != 0;
}
void ManagedScriptAdapter::CloseSettingsEdit(uint64_t sessionId, bool retainPrepared)
{
    const std::string input = retainPrepared ? "{\"retainPrepared\":true}" : "{\"retainPrepared\":false}";
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::CLOSE_SETTINGS_EDIT;
    request.generation = m_generation;
    request.integer = std::bit_cast<int64_t>(sessionId);
    request.input = input.data();
    request.inputBytes = static_cast<uint32_t>(input.size());
    ManagedBridgeReply reply;
    (void)m_runtime.Dispatch(request, reply);
}
bool ManagedScriptAdapter::ReadSettingsRevision(uint64_t& revision)
{
    ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::GET_SETTINGS_REVISION;
    request.generation = m_generation;
    request.instanceId = m_instanceId;
    ManagedBridgeReply reply;
    if (!m_runtime.Dispatch(request, reply)) {
        return false;
    }
    revision = std::bit_cast<uint64_t>(reply.integer);
    return true;
}

void ManagedScriptAdapter::CommitInstance(uint64_t generation, uint64_t instanceId,
                                        std::vector<ManagedFieldDescriptor> fields, bool preserveLifecycle)
{
    const bool faulted = m_runtimeFaulted;
    const bool blocked = RequirementsBlocked();
    const bool wasEnabled = enabled;
    // 初回 enabled 通知だけ張り直し、既存の障害・必須設定ラッチを復帰させない。
    if (!preserveLifecycle) {
        ResetLifecycleState();
        m_managedAwoken = false;
        m_managedStarted = false;
    }
    m_connectionsActive = false;
    m_runtimeFaulted = faulted;
    if (blocked) {
        BlockForMissingRequirements();
    }
    enabled = wasEnabled;
    m_generation = generation;
    m_instanceId = instanceId;
    m_fields = std::move(fields);
}

void ManagedScriptAdapter::Reflect(IReflector& reflector)
{
    (void)ReflectFields(reflector, true);
}

bool ManagedScriptAdapter::ReflectForSerialization(IReflector& reflector, std::string& diagnostic, bool invokeCallbacks)
{
    diagnostic.clear();
    if (invokeCallbacks && !m_runtimeFaulted && !RequirementsBlocked()
        && !ExecuteProfiledCallback(&Script::OnBeforeSerialize, ScriptCallbackKind::BEFORE_SERIALIZE, "OnBeforeSerialize")) {
        diagnostic = m_typeName + ".OnBeforeSerialize: " + m_faultDiagnostic;
        return false;
    }
    // 保存は欠損した必須参照を保持する。値 codec の検証だけを要求し、設定を変更しない。
    if (!ValidateSettingsJson("{}", SettingsValidationPurpose::SNAPSHOT)) {
        diagnostic = m_typeName + ": " + m_runtime.LastDiagnostic();
        return false;
    }
    return ReflectFields(reflector, false, &diagnostic);
}

bool ManagedScriptAdapter::ReflectFields(IReflector& reflector, bool write, std::string* diagnostic)
{
    // 失敗時は「型名.フィールド名: 理由」の診断を返し、開いているフィールドを閉じる。
    const auto fail = [&](const char* field, const char* reason) {
        if (diagnostic) {
            *diagnostic = m_typeName + "." + field + ": " + reason;
        }
        reflector.EndField();
        return false;
    };
    // 所有者への接続を確かめてから、フィールドを 1 つずつ Reflector へ流す。
    if (!RefreshOwnerBinding()) {
        return fail("owner", m_runtime.LastDiagnostic().c_str());
    }
    for (const auto& field : m_fields) {
        if (field.kind == ManagedValueKind::NONE) {
            continue;
        }
        // 設定 (保存・編集する値) か観測 (表示だけの値) かを見て、対象外のフィールドを飛ばす。
        const bool setting = (field.flags & kManagedFieldSetting) != 0;
        if (!setting && (!(field.flags & kManagedFieldObservation)
            || !reflector.BeginObservation(field.name.c_str(), "managed field"))) {
            continue;
        }
        // Managed 側から現在値を読む。読めないフィールドは、設定で診断が要るときだけ失敗にし、それ以外は飛ばす。
        ManagedBridgeRequest request;
        request.op = ManagedBridgeOp::READ_FIELD;
        request.generation = m_generation;
        request.instanceId = m_instanceId;
        request.input = field.name.data();
        request.inputBytes = static_cast<uint32_t>(field.name.size());
        ManagedBridgeReply value;
        std::string text;
        if (!m_runtime.Dispatch(request, value, &text)) {
            if (diagnostic && setting) {
                return fail(field.name.c_str(), m_runtime.LastDiagnostic().c_str());
            }
            continue;
        }
        BeginReflectedField(reflector, field, !write || !setting);
        FieldReflection reflection{m_runtime, *this, reflector, field, request, value, text};
        if (const char* reason = ReflectFieldValue(reflection)) {
            if (diagnostic && setting) {
                return fail(field.name.c_str(), reason);
            }
            continue;
        }
        // 書き込みが許され、設定で、値が変わったときだけ Managed 側へ書き戻す。
        if (write && setting && reflection.changed) {
            WriteReflectedField(reflection);
        }
    }
    reflector.EndField();
    return true;
}

} // namespace fbzz::scene
