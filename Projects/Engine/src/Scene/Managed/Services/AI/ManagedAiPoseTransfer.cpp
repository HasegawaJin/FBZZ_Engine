/// @file    ManagedAiPoseTransfer.cpp
/// @brief   借用した AI ポーズの入力を検証し、階層の変換計算を公開前に済ませる。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#include "ManagedAiPoseTransfer.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include "Engine/Scene/Components/Physics/RigidBodyComponent.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Math/Scalar/MathUtils.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <utility>

namespace fbzz::scene::managed_detail {
namespace {
using world_pose_detail::ComposedPose;
using world_pose_detail::ComposePose;
using world_pose_detail::HasFinitePositionAndScale;
using world_pose_detail::IsNormalizableLength;
using world_pose_detail::LoadLocalPose;
using world_pose_detail::PoseLanes;
using world_pose_detail::PREFETCH_DISTANCE;
using world_pose_detail::PrefetchPose;
using world_pose_detail::RotationLength;
using world_pose_detail::SamePoseBits;
using world_pose_detail::StoreWorldPose;
using world_pose_detail::ToQuaternion;
using world_pose_detail::ToVector3;

constexpr uint32_t HEADER_BYTES = 4, ROW_BYTES = 44, STATUS_BYTES = 4, MAX_AGENTS = 4096;
constexpr uint32_t TARGET_SLOT = UINT32_MAX - 1; ///< 並べる途中の印。対象だが、まだ m_nodes に並べていない。
constexpr uint32_t PATH_SLOT = UINT32_MAX - 2; ///< 並べる途中の印。いま親をたどっている道の上にある。

/// @brief 計算結果に影響する浮動小数点の設定 (丸めの向き・非正規化数・例外マスク) を返す。
uint32_t FloatControl()
{
    constexpr uint32_t CONTROL_MASK = 0xFFC0u;
    return _mm_getcsr() & CONTROL_MASK;
}
/// @note Math の契約を呼び出す前に、Quaternion の正規化と逆元の前提条件を確認する。
/// @see Projects/Math/src/Quaternion.cpp Quaternion::Normalized / Quaternion::Inverse.
bool Normalizable(const math::Quaternion& value, float& length)
{
    length = value.Length();
    return IsFinite(value) && std::isfinite(length) && !math::NearlyZero(length);
}
bool Normalizable(const math::Quaternion& value)
{
    float length = 0.0f;
    return Normalizable(value, length);
}
/// @pre 渡された長さは、コールバックを呼ばない同じ演算段階で Normalizable を満たした値であること。
math::Quaternion NormalizeValidated(const math::Quaternion& value, float length)
{
    const float inverse = 1.0f / length;
    return {value.x * inverse, value.y * inverse, value.z * inverse, value.w * inverse};
}
bool Invertible(const math::Quaternion& value, float& squared)
{
    squared = value.x * value.x + value.y * value.y + value.z * value.z + value.w * value.w;
    return IsFinite(value) && std::isfinite(squared) && !math::NearlyZero(squared);
}
/// @pre 渡された二乗長は Invertible を満たすこと。Quaternion::Inverse と同じ順で符号を反転する。
math::Quaternion InverseValidated(const math::Quaternion& value, float squared)
{
    const float inverse = 1.0f / squared;
    return {-value.x * inverse, -value.y * inverse, -value.z * inverse, value.w * inverse};
}
/// @note 符号付きゼロを含め、ゼロの厳密一致を使う物理用関数ではなく SetWorldPose の許容値に揃える。
math::Vector3 DividePoseScale(const math::Vector3& value, const math::Vector3& scale)
{
    return {std::abs(scale.x) > 1e-6f ? value.x / scale.x : 0.0f,
        std::abs(scale.y) > 1e-6f ? value.y / scale.y : 0.0f,
        std::abs(scale.z) > 1e-6f ? value.z / scale.z : 0.0f};
}
template<typename T> T Read(const char* bytes)
{
    T result{};
    std::memcpy(&result, bytes, sizeof(result));
    return result;
}

/// 要求のフィールドとバッファが有効かを確かめ、成功時は行数を count へ返す。入力ヘッダーはその後でだけ参照する。
ManagedBridgeStatus CheckPoseRequest(const ManagedBridgeRequest& request, bool hasResolver, uint32_t& count)
{
    // この操作が使わない要求フィールドはゼロでなければならない。
    if (request.op != ManagedBridgeOp::AI_CROWD_STEP || request.index != 1 || request.flags || !hasResolver) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (request.reserved0 || request.reserved1 || request.x != 0 || request.y != 0 || request.z != 0 || request.w != 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 要素数とバッファが有効な場合にだけ、入力ヘッダーを参照する。
    if (request.integer < 0 || request.integer > MAX_AGENTS) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!request.input || (request.outputCapacity && !request.output)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    count = static_cast<uint32_t>(request.integer);
    if (request.inputBytes != HEADER_BYTES + count * ROW_BYTES) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (Read<uint32_t>(request.input) != count) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

/// ステータスの書き込み先が入力と重複し、呼び出し元の入力スナップショットを壊さないかを返す。
bool OverlapsStatusOutput(const ManagedBridgeRequest& request, uint32_t outputBytes)
{
    const std::less<const char*> before;
    return outputBytes && before(request.input, request.output + outputBytes)
        && before(request.output, request.input + request.inputBytes);
}

/// 解決した対象が、この Scene の有効な非物理オブジェクトかを確かめる。動的ボディなど Physics が管理する対象は PHYSICS_BODY。
ManagedBridgeStatus CheckPoseTarget(Scene& scene, GameObject& object)
{
    if (object.GetScene() != &scene) {
        return ManagedBridgeStatus::SCENE_MISMATCH;
    }
    if (scene.GetGameObject(object.GetID()) != &object) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto* body = object.GetComponent<RigidBodyComponent>();
    // 明示的に設定された静的ボディは PhysicsSystem で Transform から同期し、重力は積分しない。
    // 動的ボディと通常の静的ボディは Physics が排他的に管理する。対象に含まれればパケット全体を拒否する。
    if (body && body->enabled && body->rigidBody && (!body->poseDriven || !body->rigidBody->IsStatic())) {
        return ManagedBridgeStatus::PHYSICS_BODY;
    }
    return ManagedBridgeStatus::OK;
}
}

/// @brief 前のパケットの並びを使えるかを、並びを変え得る条件がすべて同じかで決める。
/// @note GameObject は Scene が 1 個ずつ確保して持つのでアドレスは動かず、作成・破棄・親の付け替えは必ず階層の版を進める。
bool ManagedAiPoseTransfer::MatchesTopology(const Scene& scene) const
{
    return m_topologyScene == &scene && m_topologyGeneration == scene.GetRenderSceneGeneration()
        && m_topologyRevision == scene.GetHierarchyRevision()
        && std::equal(m_topologyTargets.begin(), m_topologyTargets.end(), m_entries.begin(), m_entries.end(),
            [](const GameObject* target, const Entry& entry) { return target == entry.object; });
}

/// @brief 階層の検証と並べ替えを、対象の解決がすべて終わってから行う。
bool ManagedAiPoseTransfer::BuildTopology(const Scene& scene)
{
    FBZZ_PROFILE_SCOPE("NativePoseTransfer::BuildTopology");
    m_topologyScene = nullptr;
    m_nodes.clear();
    m_topologyTargets.clear();
    m_entryNodes.assign(m_entries.size(), NO_NODE);
    m_nodeBySlot.assign(scene.EntitySlotCount(), NO_NODE);
    // 先に全対象へ印を付け、祖先や子孫が別の対象になっていないかを調べられるようにする。
    for (const Entry& entry : m_entries) {
        m_topologyTargets.push_back(entry.object);
        if (entry.object) {
            m_nodeBySlot[entry.object->GetID().index] = TARGET_SLOT;
        }
    }

    // 祖先は複数の対象で共有するので、どの対象の子孫よりも先に並べる。親の位置は m_entryNodes に控えておく。
    for (std::size_t row = 0; row < m_entries.size(); ++row) {
        if (m_entries[row].object && !AppendAncestors(scene, *m_entries[row].object, m_entryNodes[row])) {
            return false;
        }
    }
    m_ancestorCount = static_cast<uint32_t>(m_nodes.size());

    // 祖先と子孫がともに対象になる組は拒否するので、別々の対象の子孫は重ならない。
    for (std::size_t row = 0; row < m_entries.size(); ++row) {
        GameObject* const target = m_entries[row].object;
        if (!target) {
            continue;
        }
        const uint32_t slot = target->GetID().index;
        // 同じ対象の 2 行目以降は、1 行目で並べた範囲を使う。
        if (m_nodeBySlot[slot] == TARGET_SLOT && !AppendSubtree(scene, *target, m_entryNodes[row])) {
            return false;
        }
        m_entryNodes[row] = m_nodeBySlot[slot];
    }

    m_topologyScene = &scene;
    m_topologyGeneration = scene.GetRenderSceneGeneration();
    m_topologyRevision = scene.GetHierarchyRevision();
    return true;
}

/// @brief 並べ終えた祖先に着くまで親をたどり、上から順に並べる。
bool ManagedAiPoseTransfer::AppendAncestors(const Scene& scene, const GameObject& target, uint32_t& parent)
{
    parent = NO_NODE;
    m_ancestors.clear();
    for (GameObject* current = target.GetParent(); current; current = current->GetParent()) {
        const uint32_t slot = current->GetID().index;
        if (current->GetScene() != &scene || scene.GetGameObject(current->GetID()) != current || slot >= m_nodeBySlot.size()) {
            return false;
        }
        // 祖先が別の対象なら計算の順序が決まらない。たどってきた道へ戻ったなら階層が循環している。
        const uint32_t known = m_nodeBySlot[slot];
        if (known == TARGET_SLOT || known == PATH_SLOT) {
            return false;
        }
        if (known != NO_NODE) {
            parent = known;
            break;
        }
        m_nodeBySlot[slot] = PATH_SLOT;
        m_ancestors.push_back(current);
    }
    for (auto it = m_ancestors.rbegin(); it != m_ancestors.rend(); ++it) {
        const auto index = static_cast<uint32_t>(m_nodes.size());
        m_nodeBySlot[(*it)->GetID().index] = index;
        m_nodes.push_back({*it, parent});
        parent = index;
    }
    return true;
}

/// @brief 並べた個体の子を末尾へ足し続け、親が必ず子より前に来る並びにする。
bool ManagedAiPoseTransfer::AppendSubtree(const Scene& scene, GameObject& target, uint32_t parent)
{
    const std::size_t slots = m_nodeBySlot.size();
    const std::size_t begin = m_nodes.size();
    if (begin >= slots) {
        return false;
    }
    m_nodes.push_back({&target, parent});
    for (std::size_t index = begin; index < m_nodes.size(); ++index) {
        GameObject& object = *m_nodes[index].object;
        if (object.GetScene() != &scene || scene.GetGameObject(object.GetID()) != &object) {
            return false;
        }
        for (int childIndex = 0; childIndex < object.GetChildCount(); ++childIndex) {
            GameObject* const child = object.GetChild(childIndex);
            if (!child) {
                continue;
            }
            // 並びが個体の総数を超えたら、同じ個体が 2 回現れている。
            if (m_nodes.size() >= slots || child->GetParent() != &object) {
                return false;
            }
            m_nodes.push_back({child, static_cast<uint32_t>(index)});
        }
    }
    m_nodes[begin].end = static_cast<uint32_t>(m_nodes.size());
    m_nodeBySlot[target.GetID().index] = static_cast<uint32_t>(begin);
    return true;
}

/// @brief 前のパケットとローカル姿勢が同じ個体は写さず、前の計算結果を残す。
bool ManagedAiPoseTransfer::LoadRows(bool reuse)
{
    FBZZ_PROFILE_SCOPE("NativePoseTransfer::LoadRows");
    const std::size_t count = m_nodes.size();
    m_rows.resize(count);
    m_stale.resize(count);
    for (std::size_t index = 0; index < count; ++index) {
        if (index + PREFETCH_DISTANCE < count) {
            PrefetchPose(m_nodes[index + PREFETCH_DISTANCE].object->transform);
        }
        const PoseLanes local = LoadLocalPose(m_nodes[index].object->transform);
        Row& row = m_rows[index];
        const bool unchanged = reuse && SamePoseBits(row.local, local);
        m_stale[index] = unchanged ? 0 : 1;
        if (unchanged) {
            continue;
        }
        if (!HasFinitePositionAndScale(local) || !IsNormalizableLength(RotationLength(local.rotation))) {
            return false;
        }
        row.local = local;
    }
    return true;
}

/// @brief 親が計算し直されたら、その子にも印を移しながら進む。
bool ManagedAiPoseTransfer::RefreshRows(uint32_t begin, uint32_t end)
{
    for (uint32_t index = begin; index < end; ++index) {
        const uint32_t parent = m_nodes[index].parent;
        if (parent != NO_NODE && m_stale[parent]) {
            m_stale[index] = 1;
        }
        if (m_stale[index] && !UpdateRow(index)) {
            return false;
        }
    }
    return true;
}

/// @brief ローカル姿勢は LoadRows と MoveTarget で検証済みなので、計算結果だけを調べる。
bool ManagedAiPoseTransfer::UpdateRow(uint32_t index)
{
    Row& row = m_rows[index];
    const uint32_t parent = m_nodes[index].parent;
    if (parent == NO_NODE) {
        // ルートはローカルの値がそのままワールドの値になる。回転も正規化しない。
        row.world = row.local;
        return true;
    }
    const ComposedPose composed = ComposePose(m_rows[parent].world, row.local);
    if (!IsNormalizableLength(composed.rotationLength) || !HasFinitePositionAndScale(composed.world)) {
        return false;
    }
    row.world = composed.world;
    return true;
}

/// @brief 移動の前と後の両方を子孫まで計算し、どちらかで値があふれたらパケット全体を拒否する。
/// @note 同じ対象が何行も続く場合も、行ごとに計算する。後の行が、途中で起きたあふれを隠すことはない。
bool ManagedAiPoseTransfer::Stage(const Entry& entry, uint32_t node)
{
    const uint32_t end = m_nodes[node].end;
    if (!RefreshRows(node, end) || !MoveTarget(entry, node)) {
        return false;
    }
    for (uint32_t index = node; index < end; ++index) {
        if (!UpdateRow(index)) {
            return false;
        }
    }
    return true;
}

/// @brief SetWorldPose と同じ順の計算で、親から見たローカル姿勢を求める。倍率は元の値を残す。
bool ManagedAiPoseTransfer::MoveTarget(const Entry& entry, uint32_t node)
{
    Row& row = m_rows[node];
    const uint32_t parentNode = m_nodes[node].parent;
    const bool hasParent = parentNode != NO_NODE;
    math::Vector3 parentSpace;
    math::Vector3 parentScale;
    math::Quaternion localRotation;
    float localRotationLength = 0.0f;
    if (hasParent) {
        const PoseLanes& parent = m_rows[parentNode].world;
        const math::Quaternion parentRotation = ToQuaternion(parent.rotation);
        parentScale = ToVector3(parent.scale);
        float squared = 0.0f;
        if (!Invertible(parentRotation, squared)) {
            return false;
        }
        const math::Quaternion inverse = InverseValidated(parentRotation, squared);
        const math::Vector3 offset = entry.position - ToVector3(parent.position);
        if (!IsFinite(inverse) || !IsFinite(offset)) {
            return false;
        }
        parentSpace = inverse * offset;
        if (!IsFinite(parentSpace)) {
            return false;
        }
        localRotation = inverse * entry.rotation;
        if (!Normalizable(localRotation, localRotationLength)) {
            return false;
        }
    }
    // 後続の解決関数で浮動小数点環境が変わり得るため、解析済み行の長さを呼び出しの前後で使い回さない。
    // この段階はコールバックを呼ばないので、SetWorldPose の再計算を検証済みの係数で厳密に置き換えられる。
    float worldRotationLength = 0.0f;
    if (!Normalizable(entry.rotation, worldRotationLength)) {
        return false;
    }
    const math::Quaternion worldRotation = NormalizeValidated(entry.rotation, worldRotationLength);
    const math::Vector3 worldScale = ToVector3(row.world.scale);
    const math::Vector3 position = hasParent ? DividePoseScale(parentSpace, parentScale) : entry.position;
    const math::Quaternion rotation = hasParent ? NormalizeValidated(localRotation, localRotationLength) : worldRotation;
    // SetWorldPose が一時的に作る倍率も有限かを調べる。元の倍率は書き換えない。
    const math::Vector3 projectedScale = hasParent ? DividePoseScale(worldScale, parentScale) : worldScale;
    if (!IsFinite(position) || !IsFinite(rotation) || !IsFinite(projectedScale) || !IsFinite(worldRotation)) {
        return false;
    }
    row.local.position = _mm_setr_ps(position.x, position.y, position.z, 0.0f);
    row.local.rotation = math::simd::Load4(&rotation.x);
    return true;
}

ManagedBridgeStatus ManagedAiPoseTransfer::LoadEntry(Scene& scene, Entry& entry, const char* row, uint64_t lifetime,
    ObjectResolver resolver, void* resolverState)
{
    const uint64_t id = Read<uint64_t>(row);
    const uint64_t rowLifetime = Read<uint64_t>(row + 8);
    if (!id && !rowLifetime) {
        return ManagedBridgeStatus::OK;
    }
    if (rowLifetime != lifetime) {
        return ManagedBridgeStatus::SCENE_MISMATCH;
    }
    entry.status = ManagedObjectStatus::EXPIRED;
    if (!id) {
        return ManagedBridgeStatus::OK;
    }
    const ManagedBridgeStatus resolveStatus = resolver(resolverState, id, entry.object);
    if (resolveStatus != ManagedBridgeStatus::OK) {
        return resolveStatus;
    }
    if (!entry.object) {
        return ManagedBridgeStatus::OK;
    }
    const ManagedBridgeStatus targetStatus = CheckPoseTarget(scene, *entry.object);
    if (targetStatus != ManagedBridgeStatus::OK) {
        return targetStatus;
    }
    return LoadPose(entry, row);
}

ManagedBridgeStatus ManagedAiPoseTransfer::LoadPose(Entry& entry, const char* row)
{
    entry.position = {Read<float>(row + 16), Read<float>(row + 20), Read<float>(row + 24)};
    entry.rotation = {Read<float>(row + 28), Read<float>(row + 32), Read<float>(row + 36), Read<float>(row + 40)};
    float rotationLength = 0.0f;
    if (!IsFinite(entry.position) || !Normalizable(entry.rotation, rotationLength)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    entry.rotation = NormalizeValidated(entry.rotation, rotationLength);
    if (!Normalizable(entry.rotation)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    entry.status = ManagedObjectStatus::VALID;
    return ManagedBridgeStatus::OK;
}

bool ManagedAiPoseTransfer::StageAll(const Scene& scene)
{
    // 途中で失敗したパケットの計算結果は、次のパケットで使わない。
    const bool rowsReady = std::exchange(m_rowsReady, false);
    const bool sameTopology = MatchesTopology(scene);
    if (!sameTopology && !BuildTopology(scene)) {
        return false;
    }
    // 丸めの向きなどが変わると、同じ入力でも計算結果が変わる。
    const uint32_t previousControl = std::exchange(m_floatControl, FloatControl());
    if (!LoadRows(rowsReady && sameTopology && previousControl == m_floatControl)) {
        return false;
    }
    if (!RefreshRows(0, m_ancestorCount)) {
        return false;
    }
    FBZZ_PROFILE_SCOPE("NativePoseTransfer::StageSubtrees");
    for (std::size_t row = 0; row < m_entries.size(); ++row) {
        if (m_entries[row].object && !Stage(m_entries[row], m_entryNodes[row])) {
            return false;
        }
    }
    m_rowsReady = true;
    return true;
}

void ManagedAiPoseTransfer::PublishEntries(const ManagedBridgeRequest& request, uint32_t count)
{
    FBZZ_PROFILE_SCOPE("NativePoseTransfer::Publish");
    // 検証後にコールバックや解決関数の呼び出しはなく、準備段階の階層計算はすべて成功している。
    // 確定した作業領域には、検証済みの祖先と子孫のワールド姿勢がすべて入っている。
    // その値を一度だけ公開する。階層を三度目に計算しても同じ演算を繰り返すことになる。
    const std::size_t nodeCount = m_nodes.size();
    for (std::size_t index = 0; index < nodeCount; ++index) {
        if (index + PREFETCH_DISTANCE < nodeCount) {
            PrefetchPose(m_nodes[index + PREFETCH_DISTANCE].object->transform);
        }
        StoreWorldPose(m_rows[index].world, m_nodes[index].object->transform);
    }
    // ローカル姿勢が変わるのは対象だけ。倍率は元の値を保つ。
    for (std::size_t row = 0; row < m_entries.size(); ++row) {
        if (GameObject* const target = m_entries[row].object) {
            const PoseLanes& local = m_rows[m_entryNodes[row]].local;
            target->transform.position = ToVector3(local.position);
            target->transform.rotation = ToQuaternion(local.rotation);
        }
    }
    for (uint32_t index = 0; index < count; ++index) {
        const uint32_t status = static_cast<uint32_t>(m_entries[index].status);
        std::memcpy(request.output + index * STATUS_BYTES, &status, sizeof(status));
    }
}

ManagedBridgeStatus ManagedAiPoseTransfer::Run(Scene& scene, const ManagedBridgeRequest& request,
    ManagedBridgeReply& reply, ObjectResolver resolver, void* resolverState)
{
    FBZZ_PROFILE_SCOPE("LateScriptSystem::NativePoseTransfer");
    reply.index = reply.flags = reply.outputBytes = 0;
    uint32_t count = 0;
    const ManagedBridgeStatus requestStatus = CheckPoseRequest(request, resolver != nullptr, count);
    if (requestStatus != ManagedBridgeStatus::OK) {
        return requestStatus;
    }
    // 容量照会はシーンに触れず、応答に必要なサイズだけを設定する。
    const uint32_t outputBytes = count * STATUS_BYTES;
    reply.outputBytes = outputBytes;
    if (request.outputCapacity < outputBytes) {
        return ManagedBridgeStatus::BUFFER_TOO_SMALL;
    }
    if (OverlapsStatusOutput(request, outputBytes)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 全行の対象と姿勢を解決し、階層を検証してから作業領域へ反映する。
    m_entries.resize(count);
    const uint64_t lifetime = scene.GetRenderSceneGeneration();
    uint32_t applied = 0;
    for (uint32_t index = 0; index < count; ++index) {
        Entry& entry = m_entries[index];
        entry = Entry{};
        const char* row = request.input + HEADER_BYTES + index * ROW_BYTES;
        const ManagedBridgeStatus rowStatus = LoadEntry(scene, entry, row, lifetime, resolver, resolverState);
        if (rowStatus != ManagedBridgeStatus::OK) {
            return rowStatus;
        }
        if (entry.status == ManagedObjectStatus::VALID) {
            ++applied;
        }
    }
    if (!StageAll(scene)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    PublishEntries(request, count);
    reply.index = applied;
    reply.flags = count - applied;
    return ManagedBridgeStatus::OK;
}

}
