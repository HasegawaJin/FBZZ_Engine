/// @file    ManagedTransformBatch.cpp
/// @brief   作業用 Transform で事前計算してから一括操作を確定する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include "ManagedTransformBatch.hpp"
#include "Engine/Scene/Components/Physics/RigidBodyComponent.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/Systems/Transform/TransformSystem.hpp"
#include "Math/Scalar/MathUtils.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

namespace fbzz::scene::managed_detail {
namespace {

bool IsFinite(const Transform& transform)
{
    return IsFinite(transform.position) && IsFinite(transform.rotation) && IsFinite(transform.scale)
        && IsFinite(transform.worldPosition) && IsFinite(transform.worldRotation) && IsFinite(transform.worldScale);
}

/// @note 正規化と逆回転は別のゼロ判定を持つため、各 MathContract の事前条件も確認する。
/// @see Projects/Math/src/Quaternion.cpp Quaternion::Normalized / Quaternion::Inverse。
bool FiniteNormalization(const math::Quaternion& value)
{
    if (!IsFinite(value)) {
        return false;
    }
    const float length = value.Length();
    return std::isfinite(length) && !math::NearlyZero(length);
}

bool FiniteInverse(const math::Quaternion& value)
{
    if (!IsFinite(value)) {
        return false;
    }
    const float lengthSq = value.x * value.x + value.y * value.y
        + value.z * value.z + value.w * value.w;
    return std::isfinite(lengthSq) && !math::NearlyZero(lengthSq);
}

template<typename T>
T Read(const char* bytes)
{
    T value{};
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

template<typename T>
void Write(char* bytes, const T& value)
{
    std::memcpy(bytes, &value, sizeof(value));
}

}

Transform* ManagedTransformBatch::Shadow(GameObject& object)
{
    const uint32_t index = object.GetID().index;
    if (index >= m_shadow.size()) {
        return nullptr;
    }
    if (m_cloneEpoch[index] != m_epoch) {
        m_shadow[index] = object.transform;
        m_cloneEpoch[index] = m_epoch;
    }
    return &m_shadow[index];
}

bool ManagedTransformBatch::Update(GameObject& object, bool shadow)
{
    GameObject* parent = object.GetParent();
    Transform* transform = shadow ? Shadow(object) : &object.transform;
    const Transform* parentTransform = parent ? (shadow ? Shadow(*parent) : &parent->transform) : nullptr;
    if (!transform || (parent && !parentTransform)) {
        return false;
    }
    if (shadow) {
        if (!IsFinite(transform->position) || !IsFinite(transform->scale)
            || !FiniteNormalization(transform->rotation)) {
            return false;
        }
        if (parentTransform && (!IsFinite(parentTransform->worldPosition)
            || !IsFinite(parentTransform->worldScale) || !FiniteNormalization(parentTransform->worldRotation)
            || !FiniteNormalization(parentTransform->worldRotation * transform->rotation))) {
            return false;
        }
    }
    UpdateWorldTransform(*transform, parentTransform);
    return !shadow || IsFinite(*transform);
}

bool ManagedTransformBatch::Synchronize(GameObject& root, bool shadow)
{
    return SynchronizeAncestors(root, shadow) && SynchronizeSubtree(root, shadow);
}

bool ManagedTransformBatch::SynchronizeAncestors(GameObject& root, bool shadow)
{
    Scene* scene = root.GetScene();
    if (!scene) {
        return false;
    }
    const size_t slots = scene->EntitySlotCount();
    m_ancestors.clear();
    for (GameObject* parent = root.GetParent(); parent; parent = parent->GetParent()) {
        if (m_ancestors.size() >= slots || parent->GetScene() != scene
            || scene->GetGameObject(parent->GetID()) != parent) {
            return false;
        }
        m_ancestors.push_back(parent);
    }
    for (auto it = m_ancestors.rbegin(); it != m_ancestors.rend(); ++it)
        if (!Update(**it, shadow)) {
            return false;
        }
    return true;
}

bool ManagedTransformBatch::SynchronizeSubtree(GameObject& root, bool shadow)
{
    Scene* scene = root.GetScene();
    if (!scene) {
        return false;
    }
    const size_t slots = scene->EntitySlotCount();
    m_queue.clear();
    m_queue.push_back(&root);
    for (size_t i = 0; i < m_queue.size(); ++i) {
        GameObject& object = *m_queue[i];
        if (object.GetScene() != scene || scene->GetGameObject(object.GetID()) != &object
            || !Update(object, shadow)) {
            return false;
        }
        for (int childIndex = 0; childIndex < object.GetChildCount(); ++childIndex) {
            if (GameObject* child = object.GetChild(childIndex)) {
                if (m_queue.size() >= slots || child->GetParent() != &object) {
                    return false;
                }
                m_queue.push_back(child);
            }
        }
    }
    return true;
}

bool ManagedTransformBatch::PrepareWrite(Entry& entry, bool translate, const math::Vector3& displacement)
{
    GameObject& object = *entry.object;
    Transform* transform = Shadow(object);
    if (!transform) {
        return false;
    }
    // 最初の world 読み取りは描画補間も含む現在値。setter の祖先同期より前に加算する。
    if (translate) {
        entry.position = transform->worldPosition + displacement;
    }
    if (!IsFinite(entry.position) || !Synchronize(object, true)) {
        return false;
    }
    const math::Quaternion localRotation = transform->rotation;
    const math::Vector3 localScale = transform->scale;
    GameObject* parent = object.GetParent();
    const Transform* parentTransform = parent ? Shadow(*parent) : nullptr;
    if (parent && !parentTransform) {
        return false;
    }
    if (parentTransform) {
        if (!FiniteInverse(parentTransform->worldRotation)) {
            return false;
        }
        const math::Quaternion inverse = parentTransform->worldRotation.Inverse();
        if (!IsFinite(inverse) || !FiniteNormalization(inverse * transform->worldRotation)) {
            return false;
        }
        // ゼロスケール投影で隠れる非有限値も、親との差分と逆回転の段階で拒否する。
        const math::Vector3 offset = entry.position - parentTransform->worldPosition;
        if (!IsFinite(offset) || !IsFinite(inverse * offset)) {
            return false;
        }
    }
    SetWorldPose(*transform, parentTransform, entry.position, transform->worldRotation, transform->worldScale);
    // 位置操作は local 回転とスケールを変更しない。逆算の非有限値は復元で隠す前に拒否する。
    if (!IsFinite(*transform)) {
        return false;
    }
    transform->rotation = localRotation;
    transform->scale = localScale;
    return Synchronize(object, true);
}

void ManagedTransformBatch::ApplyWrite(const Entry& entry)
{
    GameObject& object = *entry.object;
    Synchronize(object, false);
    const math::Quaternion localRotation = object.transform.rotation;
    const math::Vector3 localScale = object.transform.scale;
    SetWorldPose(object, entry.position, object.transform.worldRotation, object.transform.worldScale);
    object.transform.rotation = localRotation;
    object.transform.scale = localScale;
    Synchronize(object, false);
}

bool ManagedTransformBatch::CanStageIndependentRoots(const Scene& scene)
{
    BeginEpoch(scene);
    for (const Entry& entry : m_entries) {
        if (!entry.apply) {
            continue;
        }
        GameObject& object = *entry.object;
        const uint32_t index = object.GetID().index;
        if (object.GetScene() != &scene || scene.GetGameObject(object.GetID()) != &object
            || object.GetParent() || object.GetChildCount() != 0
            || index >= m_cloneEpoch.size() || m_cloneEpoch[index] == m_epoch) {
            return false;
        }
        m_cloneEpoch[index] = m_epoch;
    }
    return true;
}

bool ManagedTransformBatch::StageIndependentRoots(bool translate, const math::Vector3& displacement)
{
    m_rootShadow.resize(m_entries.size());
    for (size_t index = 0; index < m_entries.size(); ++index)
        if (m_entries[index].apply) {
            m_rootShadow[index] = m_entries[index].object->transform;
        }
    for (size_t index = 0; index < m_entries.size(); ++index) {
        Entry& entry = m_entries[index];
        if (!entry.apply) {
            continue;
        }
        Transform& transform = m_rootShadow[index];
        // translate は local 同期前の world キャッシュに加算し、既存 setter と同じ初期値を使う。
        if (translate) {
            entry.position = transform.worldPosition + displacement;
        }
        if (!IsFinite(entry.position) || !IsFinite(transform.position) || !IsFinite(transform.scale)
            || !FiniteNormalization(transform.rotation)) {
            return false;
        }
        // 独立ルートの位置変更後は local 回転・拡縮を保持し、world はそれぞれの local と一致する。
        transform.position = entry.position;
        UpdateWorldTransform(transform, nullptr);
        if (!IsFinite(transform)) {
            return false;
        }
    }
    return true;
}

void ManagedTransformBatch::CommitIndependentRoots()
{
    for (size_t index = 0; index < m_entries.size(); ++index)
        if (m_entries[index].apply) {
            m_entries[index].object->transform = m_rootShadow[index];
        }
}

void ManagedTransformBatch::BeginEpoch(const Scene& scene)
{
    const size_t slots = scene.EntitySlotCount();
    if (m_cloneEpoch.size() != slots) {
        m_cloneEpoch.resize(slots);
    }
    if (++m_epoch == 0) {
        std::fill(m_cloneEpoch.begin(), m_cloneEpoch.end(), 0);
        m_epoch = 1;
    }
}

void ManagedTransformBatch::BeginShadow(const Scene& scene)
{
    BeginEpoch(scene);
    const size_t slots = scene.EntitySlotCount();
    if (m_shadow.size() != slots) {
        m_shadow.resize(slots);
    }
}

void ManagedTransformBatch::CommitShadow()
{
    for (GameObject* object : m_ancestors) {
        object->transform = *Shadow(*object);
    }
    for (GameObject* object : m_queue) {
        object->transform = *Shadow(*object);
    }
}

ManagedBridgeStatus ManagedTransformBatch::RunPosition(GameObject& target,
    const ManagedBridgeRequest& request)
{
    if (request.op != ManagedBridgeOp::TRANSFORM_WRITE_LOCAL
        && request.op != ManagedBridgeOp::TRANSFORM_WRITE_WORLD
        && request.op != ManagedBridgeOp::TRANSFORM_TRANSLATE_LOCAL) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (request.flags || request.index || request.inputBytes) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const math::Vector3 value{request.x, request.y, request.z};
    if (!IsFinite(value)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!target.GetScene()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    BeginShadow(*target.GetScene());
    if (request.op == ManagedBridgeOp::TRANSFORM_WRITE_WORLD) {
        Entry entry;
        entry.object = &target;
        entry.position = value;
        if (!PrepareWrite(entry, false, math::Vector3::ZERO)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else {
        Transform* transform = Shadow(target);
        if (!transform) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (request.op == ManagedBridgeOp::TRANSFORM_WRITE_LOCAL) {
            transform->position = value;
        }
        else {
            transform->Translate(value);
        }
        if (!Synchronize(target, true)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    CommitShadow();
    return ManagedBridgeStatus::OK;
}

namespace {

/// 回転の加算の前処理。零軸は C++ proxy と同じ完全な no-op で、描画補間された world キャッシュも同期しない。
/// @return 処理を終えるなら返す状態、続行するなら nullopt。
std::optional<ManagedBridgeStatus> CheckRotateAxis(const ManagedBridgeRequest& request, const math::Vector3& axis)
{
    const float lengthSq = axis.LengthSq();
    if (!std::isfinite(request.w) || !std::isfinite(lengthSq)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (lengthSq < math::EPSILON * math::EPSILON) {
        return ManagedBridgeStatus::OK;
    }
    return std::nullopt;
}

/// 回転の加算。回転軸は親のローカル空間、角度は度単位。現在のローカル回転へ左から掛ける (新しい回転 = delta * 現在の回転)。
bool StageRotateBy(Transform& transform, const ManagedBridgeRequest& request, const math::Vector3& axis)
{
    const math::Quaternion delta = math::Quaternion::FromAxisAngle(axis.Normalized(), request.w * math::DEG2RAD);
    const math::Quaternion rotation = delta * transform.rotation;
    if (!FiniteNormalization(rotation)) {
        return false;
    }
    transform.rotation = rotation.Normalized();
    return true;
}

/// 注視。自分と重なる対象は回転しない。親子計算を変更せず、MathContract の前提を満たしてから呼ぶ。
/// @see Projects/Engine/src/Scene/Hierarchy/Transform.cpp Transform::LookAt。
bool StageLookAt(Transform& transform, const math::Vector3& point)
{
    const math::Vector3 direction = point - transform.worldPosition;
    const float lengthSq = direction.LengthSq();
    if (!IsFinite(direction) || !std::isfinite(lengthSq)) {
        return false;
    }
    if (lengthSq < 1e-6f) {
        return true;
    }
    if (!FiniteInverse(transform.rotation)) {
        return false;
    }
    const math::Quaternion parentRotation = transform.worldRotation * transform.rotation.Inverse();
    if (!FiniteInverse(parentRotation)) {
        return false;
    }
    transform.LookAt(point);
    return true;
}

/// 姿勢の書き込みの操作かを返す。
bool IsPoseWriteOp(ManagedBridgeOp op)
{
    return op == ManagedBridgeOp::TRANSFORM_WRITE_LOCAL_ROTATION || op == ManagedBridgeOp::TRANSFORM_WRITE_WORLD_ROTATION
        || op == ManagedBridgeOp::TRANSFORM_WRITE_LOCAL_SCALE || op == ManagedBridgeOp::TRANSFORM_ROTATE
        || op == ManagedBridgeOp::TRANSFORM_LOOK_AT;
}

/// Vector3 の値を応答へ書く。
ManagedBridgeStatus ReplyVector3(ManagedBridgeReply& reply, const math::Vector3& value)
{
    reply.valueKind = ManagedValueKind::VECTOR3;
    reply.x = value.x;
    reply.y = value.y;
    reply.z = value.z;
    return ManagedBridgeStatus::OK;
}

/// 読み取りの操作は、ここで値を返す。書き込みの操作は nullopt を返して後の共通処理へ進め、それ以外は UNSUPPORTED。
std::optional<ManagedBridgeStatus> ReadPose(GameObject& target, const ManagedBridgeRequest& request, ManagedBridgeReply& reply)
{
    switch (request.op) {
    case ManagedBridgeOp::TRANSFORM_READ_ROTATION: {
        if (request.index > 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const math::Quaternion& rotation = request.index ? target.transform.worldRotation : target.transform.rotation;
        reply.x = rotation.x;
        reply.y = rotation.y;
        reply.z = rotation.z;
        reply.w = rotation.w;
        return ManagedBridgeStatus::OK;
    }
    case ManagedBridgeOp::TRANSFORM_READ_SCALE:
        if (request.index) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return ReplyVector3(reply, target.transform.scale);
    case ManagedBridgeOp::TRANSFORM_READ_DIRECTION:
        if (request.index > 2) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (request.index == 0) {
            return ReplyVector3(reply, target.transform.Forward());
        }
        return ReplyVector3(reply, request.index == 1 ? target.transform.Right() : target.transform.Up());
    default:
        if (IsPoseWriteOp(request.op)) {
            return std::nullopt;
        }
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

}

/// 集約操作の入力の形を確かめ、操作の種類と行の大きさを shape へ書く。
ManagedBridgeStatus ManagedTransformBatch::CheckAggregateRequest(const ManagedBridgeRequest& request, bool hasResolver,
    size_t inputSize, AggregateShape& shape)
{
    shape.read = request.op == ManagedBridgeOp::OBJECTS_READ_WORLD_POSITIONS;
    shape.set = request.op == ManagedBridgeOp::OBJECTS_SET_WORLD_POSITIONS;
    shape.translate = request.op == ManagedBridgeOp::OBJECTS_TRANSLATE_WORLD;
    if ((!shape.read && !shape.set && !shape.translate) || !hasResolver
        || (shape.translate ? (request.flags & ~1u) != 0 : request.flags != 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    shape.inputStride = shape.set ? kManagedBatchSetItemBytes : kManagedBatchReferenceBytes;
    shape.outputStride = 0u;
    if (shape.read) {
        shape.outputStride = kManagedBatchReadItemBytes;
    } else if (shape.set) {
        shape.outputStride = kManagedBatchStatusBytes;
    }
    if (inputSize != static_cast<uint64_t>(request.index) * shape.inputStride) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    shape.displacement = {request.x, request.y, request.z};
    if (shape.translate && !IsFinite(shape.displacement)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

/// 入力の 1 行を読み、トークンと寿命から対象を解決して entry へ書く。空行と失効した行は対象なしのまま OK を返す。
ManagedBridgeStatus ManagedTransformBatch::LoadAggregateEntry(const AggregateEnv& env, const AggregateShape& shape,
    const ManagedBridgeRequest& request, const char* row, Entry& entry)
{
    // 入力の行から、オブジェクトのトークンと寿命を読む。空の行は飛ばす。
    const uint64_t objectId = Read<uint64_t>(row);
    const uint64_t rowLifetime = Read<uint64_t>(row + sizeof(uint64_t));
    if (!objectId && !rowLifetime) {
        return ManagedBridgeStatus::OK;
    }
    // 別のシーンの行は拒否する。
    if (rowLifetime != env.scene.GetRenderSceneGeneration()) {
        return ManagedBridgeStatus::SCENE_MISMATCH;
    }
    entry.status = ManagedObjectStatus::EXPIRED;
    if (!objectId) {
        return ManagedBridgeStatus::OK;
    }
    // トークンからオブジェクトを解決し、非アクティブなものと物理ボディを持つものを除く。
    const auto status = env.resolver(env.resolverState, objectId, entry.object);
    if (status != ManagedBridgeStatus::OK) {
        return status;
    }
    if (!entry.object) {
        return ManagedBridgeStatus::OK;
    }
    if (shape.translate && (request.flags & 1u) && !entry.object->activeInHierarchy()) {
        return ManagedBridgeStatus::OK;
    }
    if (!shape.read) {
        const auto* body = entry.object->GetComponent<RigidBodyComponent>();
        if (body && body->enabled && body->rigidBody) {
            return ManagedBridgeStatus::PHYSICS_BODY;
        }
    }
    entry.status = ManagedObjectStatus::VALID;
    entry.apply = true;
    // 読み取りは現在のワールド位置を、書き込みは入力の位置を、有限かを確かめて保持する。
    if (shape.read) {
        entry.position = entry.object->transform.worldPosition;
    } else if (shape.set) {
        entry.position = {Read<float>(row + 16), Read<float>(row + 20), Read<float>(row + 24)};
    }
    return IsFinite(entry.position) ? ManagedBridgeStatus::OK : ManagedBridgeStatus::INVALID_ARGUMENT;
}

/// 書き込んだ分のワールド変換を計算し、publish なら実体へ反映する。1 つでも計算に失敗すれば false。
bool ManagedTransformBatch::StageAggregateWrites(Scene& scene, const AggregateShape& shape, bool publish)
{
    if (CanStageIndependentRoots(scene)) {
        if (!StageIndependentRoots(shape.translate, shape.displacement)) {
            return false;
        }
        if (publish) {
            CommitIndependentRoots();
        }
        return true;
    }
    BeginShadow(scene);
    for (Entry& entry : m_entries) {
        if (entry.apply && !PrepareWrite(entry, shape.translate, shape.displacement)) {
            return false;
        }
    }
    if (!publish) {
        return true;
    }
    for (const Entry& entry : m_entries) {
        if (entry.apply) {
            ApplyWrite(entry);
        }
    }
    return true;
}

/// 成功が確定してから、output の借用領域へ行ごとの状態 (読み取りなら位置も) を書く。失効 slot の位置はゼロのまま残す。
void ManagedTransformBatch::WriteAggregateOutput(const AggregateShape& shape, uint32_t count, std::span<char> output) const
{
    for (uint32_t i = 0; i < count && shape.outputStride; ++i) {
        const Entry& entry = m_entries[i];
        char* row = output.data() + static_cast<size_t>(i) * shape.outputStride;
        Write(row, static_cast<uint32_t>(entry.status));
        if (shape.read) {
            Write(row + 4, entry.position.x);
            Write(row + 8, entry.position.y);
            Write(row + 12, entry.position.z);
        }
    }
}

/// 回転の書き込みを作業用 Transform へ反映する。回転が有限かを確かめて正規化し、ワールド回転なら親の回転を打ち消してローカルへ直す。
bool ManagedTransformBatch::StageRotation(GameObject& target, Transform& transform, const ManagedBridgeRequest& request)
{
    math::Quaternion rotation{request.x, request.y, request.z, request.w};
    if (!FiniteNormalization(rotation)) {
        return false;
    }
    if (request.op == ManagedBridgeOp::TRANSFORM_WRITE_WORLD_ROTATION) {
        // 描画補間のキャッシュは逆算に使わず、祖先をローカル姿勢から確定して回転成分だけを書き換える。
        if (!SynchronizeAncestors(target, true)) {
            return false;
        }
        rotation = rotation.Normalized();
        if (auto* parent = target.GetParent()) {
            const auto* parentTransform = Shadow(*parent);
            if (!parentTransform || !FiniteNormalization(parentTransform->worldRotation)) {
                return false;
            }
            rotation = parentTransform->worldRotation.Normalized().Inverse() * rotation;
            if (!FiniteNormalization(rotation)) {
                return false;
            }
            rotation = rotation.Normalized();
        }
    }
    transform.rotation = rotation;
    return true;
}

/// 作業用 Transform へ書き込みの操作を反映する。ローカルの回転・拡大は直接書き、それ以外は祖先を同期してから回転の加算か注視を行う。
bool ManagedTransformBatch::StagePoseWrite(GameObject& target, Transform& transform, const ManagedBridgeRequest& request)
{
    const math::Vector3 value{request.x, request.y, request.z};
    switch (request.op) {
    case ManagedBridgeOp::TRANSFORM_WRITE_LOCAL_ROTATION:
    case ManagedBridgeOp::TRANSFORM_WRITE_WORLD_ROTATION:
        return StageRotation(target, transform, request);
    case ManagedBridgeOp::TRANSFORM_WRITE_LOCAL_SCALE:
        transform.scale = value;
        return true;
    case ManagedBridgeOp::TRANSFORM_ROTATE:
        return Synchronize(target, true) && StageRotateBy(transform, request, value);
    default:
        return Synchronize(target, true) && StageLookAt(transform, value);
    }
}

ManagedBridgeStatus ManagedTransformBatch::RunPose(GameObject& target,
    const ManagedBridgeRequest& request, ManagedBridgeReply& reply)
{
    // 姿勢の操作は、フラグと入力バイトを持たない要求だけを受け付ける。
    if (request.flags || request.inputBytes) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (const auto readStatus = ReadPose(target, request, reply)) {
        return *readStatus;
    }
    // 書き込みの操作は、物理ボディのある対象を拒否し、入力が有限であることを確かめる。
    if (request.index) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto* body = target.GetComponent<RigidBodyComponent>();
    if (body && body->enabled && body->rigidBody) {
        return ManagedBridgeStatus::PHYSICS_BODY;
    }
    const math::Vector3 value{request.x, request.y, request.z};
    if (!IsFinite(value)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (request.op == ManagedBridgeOp::TRANSFORM_ROTATE) {
        if (const auto axisStatus = CheckRotateAxis(request, value)) {
            return *axisStatus;
        }
    }
    if (!target.GetScene()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    BeginShadow(*target.GetScene());
    Transform* transform = Shadow(target);
    if (!transform || !StagePoseWrite(target, *transform, request)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // ワールド回転の書き込みは、回転成分だけを書き換えたサブツリーを同期する。
    const bool worldRotationWrite = request.op == ManagedBridgeOp::TRANSFORM_WRITE_WORLD_ROTATION;
    const bool synchronized = worldRotationWrite ? SynchronizeSubtree(target, true) : Synchronize(target, true);
    if (!synchronized) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    CommitShadow();
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedTransformBatch::Run(Scene& scene, const ManagedBridgeRequest& request,
    ManagedBridgeReply& reply, ObjectResolver resolver, void* resolverState)
{
    if ((request.inputBytes && !request.input) || (request.outputCapacity && !request.output)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return RunAggregate({scene, resolver, resolverState}, request, {request.input, request.inputBytes},
        {request.output, request.outputCapacity}, reply);
}

ManagedBridgeStatus ManagedTransformBatch::RunAggregate(const AggregateEnv& env, const ManagedBridgeRequest& request,
    std::span<const char> input, std::span<char> output, ManagedBridgeReply& reply, bool publish)
{
    // 応答を初期化し、op・入力と出力のサイズを検査する。
    reply.index = 0;
    reply.flags = 0;
    reply.outputBytes = 0;
    AggregateShape shape;
    const ManagedBridgeStatus shapeStatus = CheckAggregateRequest(request, env.resolver != nullptr, input.size(), shape);
    if (shapeStatus != ManagedBridgeStatus::OK) {
        return shapeStatus;
    }
    const uint64_t outputBytes = static_cast<uint64_t>(request.index) * shape.outputStride;
    reply.outputBytes = outputBytes <= UINT32_MAX ? static_cast<uint32_t>(outputBytes) : 0;
    if (outputBytes > output.size()) {
        return ManagedBridgeStatus::BUFFER_TOO_SMALL;
    }

    // 行ごとにオブジェクトのトークンと寿命を解決する。別のシーンのものは拒否し、失効したものは EXPIRED にする。
    m_entries.resize(request.index);
    uint32_t applied = 0;
    for (uint32_t i = 0; i < request.index; ++i) {
        Entry& entry = m_entries[i];
        entry = Entry{};
        const char* row = input.data() + static_cast<size_t>(i) * shape.inputStride;
        const ManagedBridgeStatus rowStatus = LoadAggregateEntry(env, shape, request, row, entry);
        if (rowStatus != ManagedBridgeStatus::OK) {
            return rowStatus;
        }
        applied += entry.apply ? 1u : 0u;
    }

    // 書き込んだ分があれば、ワールド変換の更新を依頼する。
    if (!shape.read && applied && !StageAggregateWrites(env.scene, shape, publish)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    WriteAggregateOutput(shape, request.index, output);
    reply.index = applied;
    reply.flags = request.index - applied;
    return ManagedBridgeStatus::OK;
}

}
