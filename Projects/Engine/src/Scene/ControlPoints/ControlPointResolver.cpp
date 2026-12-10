/// @file    ControlPointResolver.cpp
/// @brief   ControlPoint 参照の owner-relative 数値解決。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include "ControlPointInternals.hpp"
#include <Engine/Scene/ControlPoints/ControlPointResolver.hpp>

#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fbzz::scene {
namespace {

using control_point_detail::FNV_OFFSET;
using control_point_detail::HashFloat;
using control_point_detail::HashString;
using control_point_detail::HashValue;
using control_point_detail::HashVector;

constexpr double MIN_ABS_SCALE = 1.0e-6;
constexpr double QUATERNION_LENGTH_TOLERANCE = 1.0e-3;

struct Double3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

bool IsUnitQuaternion(const math::Quaternion& value)
{
    if (!math::IsFinite(value)) {
        return false;
    }
    const double length = std::sqrt(static_cast<double>(value.x) * value.x
                                  + static_cast<double>(value.y) * value.y
                                  + static_cast<double>(value.z) * value.z
                                  + static_cast<double>(value.w) * value.w);
    return std::isfinite(length) && std::abs(length - 1.0) <= QUATERNION_LENGTH_TOLERANCE;
}

bool IsInvertibleScale(const math::Vector3& value)
{
    return math::IsFinite(value) && std::abs(value.x) > MIN_ABS_SCALE
        && std::abs(value.y) > MIN_ABS_SCALE && std::abs(value.z) > MIN_ABS_SCALE;
}

bool IsFiniteTransform(const Transform& transform, bool requireInvertibleScale)
{
    return math::IsFinite(transform.position) && math::IsFinite(transform.worldPosition)
        && math::IsFinite(transform.scale) && math::IsFinite(transform.worldScale)
        && IsUnitQuaternion(transform.rotation) && IsUnitQuaternion(transform.worldRotation)
        && (!requireInvertibleScale || (IsInvertibleScale(transform.scale)
                                        && IsInvertibleScale(transform.worldScale)));
}

Double3 Add(Double3 lhs, Double3 rhs)
{
    return {lhs.x + rhs.x, lhs.y + rhs.y, lhs.z + rhs.z};
}

Double3 Hadamard(Double3 lhs, const math::Vector3& rhs)
{
    return {lhs.x * rhs.x, lhs.y * rhs.y, lhs.z * rhs.z};
}

Double3 Hadamard(Double3 lhs, Double3 rhs)
{
    return {lhs.x * rhs.x, lhs.y * rhs.y, lhs.z * rhs.z};
}

Double3 Rotate(const math::Quaternion& rotation, Double3 value)
{
    const Double3 axis{rotation.x, rotation.y, rotation.z};
    const Double3 cross1{
        axis.y * value.z - axis.z * value.y,
        axis.z * value.x - axis.x * value.z,
        axis.x * value.y - axis.y * value.x};
    const Double3 cross2{
        axis.y * cross1.z - axis.z * cross1.y,
        axis.z * cross1.x - axis.x * cross1.z,
        axis.x * cross1.y - axis.y * cross1.x};
    return {value.x + 2.0 * (rotation.w * cross1.x + cross2.x),
            value.y + 2.0 * (rotation.w * cross1.y + cross2.y),
            value.z + 2.0 * (rotation.w * cross1.z + cross2.z)};
}

bool ToVector3(Double3 value, math::Vector3& out)
{
    if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)
        || std::abs(value.x) > static_cast<double>(std::numeric_limits<float>::max())
        || std::abs(value.y) > static_cast<double>(std::numeric_limits<float>::max())
        || std::abs(value.z) > static_cast<double>(std::numeric_limits<float>::max())) {
        return false;
    }
    out = {static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)};
    return math::IsFinite(out);
}

bool OwnerLocalPosition(const GameObject& owner, const GameObject& target, math::Vector3& out)
{
    if (&owner == &target) {
        out = math::Vector3::ZERO;
        return true;
    }

    if (target.IsDescendantOf(owner)) {
        std::vector<const GameObject*> chain;
        for (const GameObject* current = &target; current && current != &owner; current = current->GetParent()) {
            if (!IsFiniteTransform(current->transform, true)) {
                return false;
            }
            chain.push_back(current);
        }
        if (chain.empty() || chain.back()->GetParent() != &owner) {
            return false;
        }

        Double3 relativeWorld{};
        for (auto current = chain.rbegin(); current != chain.rend(); ++current) {
            const Transform& transform = (*current)->transform;
            const GameObject* parent = (*current)->GetParent();
            if (!parent || !IsFiniteTransform(parent->transform, true)) {
                return false;
            }
            const Double3 localPosition{transform.position.x, transform.position.y, transform.position.z};
            relativeWorld = Add(relativeWorld, Rotate(parent->transform.worldRotation,
                Hadamard(localPosition, parent->transform.worldScale)));
        }
        const math::Quaternion inverseOwnerRotation{
            -owner.transform.worldRotation.x,
            -owner.transform.worldRotation.y,
            -owner.transform.worldRotation.z,
             owner.transform.worldRotation.w};
        const Double3 ownerLocal = Rotate(inverseOwnerRotation, relativeWorld);
        return ToVector3({ownerLocal.x / owner.transform.worldScale.x,
                          ownerLocal.y / owner.transform.worldScale.y,
                          ownerLocal.z / owner.transform.worldScale.z}, out);
    }

    const Double3 worldDelta{
        static_cast<double>(target.transform.worldPosition.x) - owner.transform.worldPosition.x,
        static_cast<double>(target.transform.worldPosition.y) - owner.transform.worldPosition.y,
        static_cast<double>(target.transform.worldPosition.z) - owner.transform.worldPosition.z};
    // 単位クォータニオンであることを検証済みなので、所有オブジェクトの回転の逆元には共役を使える。
    const math::Quaternion inverse{-owner.transform.worldRotation.x,
                                   -owner.transform.worldRotation.y,
                                   -owner.transform.worldRotation.z,
                                    owner.transform.worldRotation.w};
    const Double3 rotated = Rotate(inverse, worldDelta);
    return ToVector3({rotated.x / owner.transform.worldScale.x,
                      rotated.y / owner.transform.worldScale.y,
                      rotated.z / owner.transform.worldScale.z}, out);
}

void HashQuaternion(uint64_t& hash, const math::Quaternion& value)
{
    HashFloat(hash, value.x);
    HashFloat(hash, value.y);
    HashFloat(hash, value.z);
    HashFloat(hash, value.w);
}

}

namespace {

/// @brief GUID から対象を引くための Scene 走査の結果。キャッシュで解決できた参照だけなら使わない。
struct GuidLookup {
    std::unordered_map<std::string, GameObject*> slow; ///< キャッシュで解決できなかった GUID と、見つけた個体。
    bool needed = false; ///< キャッシュが失効した参照があり、Scene 走査が必要か。
};

/// @brief 所有者のローカル座標へ変換するため、所有者とその姿勢・参照数を先に検査する。
/// @return 検査を通った所有者。失敗は null で、status に理由を書く。
GameObject* FindValidOwner(Scene& scene, EntityID ownerId, std::size_t bindingCount, ControlPointResolveStatus& status)
{
    GameObject* owner = scene.GetGameObject(ownerId);
    if (!owner) {
        status = ControlPointResolveStatus::INVALID_OWNER;
        return nullptr;
    }
    if (!scene.IsValid(ownerId)) {
        status = ControlPointResolveStatus::INVALID_OWNER;
        return nullptr;
    }
    if (!IsFiniteTransform(owner->transform, true)) {
        status = ControlPointResolveStatus::INVALID_OWNER_TRANSFORM;
        return nullptr;
    }
    if (bindingCount > MAX_CONTROL_POINT_BINDINGS) {
        status = ControlPointResolveStatus::TOO_MANY_BINDINGS;
        return nullptr;
    }
    return owner;
}

/// @brief 点の識別子を検査し、現在の Scene 世代で借用できる参照が失効したら GUID 検索を準備する。
bool CheckBindingsAndPrepareLookup(Scene& scene, std::span<const ControlPointBinding> bindings,
                                   uint64_t sceneGeneration, GuidLookup& lookup, ControlPointResolveStatus& status)
{
    std::unordered_set<uint32_t> bindingIds;
    bindingIds.reserve(bindings.size());
    for (const ControlPointBinding& binding : bindings) {
        if (binding.stableId == 0 || binding.stableId > static_cast<uint32_t>((std::numeric_limits<int32_t>::max)())) {
            status = ControlPointResolveStatus::INVALID_BINDING_ID;
            return false;
        }
        if (!bindingIds.insert(binding.stableId).second) {
            status = ControlPointResolveStatus::DUPLICATE_BINDING_ID;
            return false;
        }
        if (!binding.target) {
            status = ControlPointResolveStatus::NULL_REFERENCE;
            return false;
        }
        const ObjectReference& reference = *binding.target;
        if (reference.guid.empty()) {
            reference.id = EntityID::INVALID;
            reference.sceneGeneration = sceneGeneration;
            status = ControlPointResolveStatus::NULL_REFERENCE;
            return false;
        }
        const GameObject* cached = reference.sceneGeneration == sceneGeneration && scene.IsValid(reference.id)
            ? scene.GetGameObject(reference.id) : nullptr;
        if (!cached || cached->instanceId != reference.guid) {
            lookup.needed = true;
        }
        if (lookup.needed) {
            lookup.slow.try_emplace(reference.guid, nullptr);
        }
    }
    return true;
}

/// @brief キャッシュで解決できない GUID を一回の Scene 走査で引く。先に現れた個体を採用する。
void CollectGuidLookup(Scene& scene, GuidLookup& lookup)
{
    if (!lookup.needed || lookup.slow.empty()) {
        return;
    }
    for (GameObject& object : scene.GameObjects()) {
        const auto found = lookup.slow.find(object.instanceId);
        if (found != lookup.slow.end() && !found->second) {
            found->second = &object;
        }
    }
}

/// @brief 対象のオブジェクトを、参照の ID から引く。世代が古ければ GUID で引き直し、参照のキャッシュを更新する。
/// @return 見つかった対象。失敗は null で、status に理由を書く。
GameObject* FindBindingTarget(Scene& scene, const ObjectReference& reference, uint64_t sceneGeneration,
                              const GuidLookup& lookup, ControlPointResolveStatus& status)
{
    if (reference.guid.empty()) {
        reference.id = EntityID::INVALID;
        reference.sceneGeneration = sceneGeneration;
        status = ControlPointResolveStatus::NULL_REFERENCE;
        return nullptr;
    }
    GameObject* target = nullptr;
    if (reference.sceneGeneration == sceneGeneration && scene.IsValid(reference.id)) {
        GameObject* cached = scene.GetGameObject(reference.id);
        if (cached && cached->instanceId == reference.guid) {
            target = cached;
        }
    }
    if (!target) {
        const auto found = lookup.slow.find(reference.guid);
        if (found != lookup.slow.end()) {
            target = found->second;
        }
    }
    if (!target) {
        reference.id = EntityID::INVALID;
        reference.sceneGeneration = sceneGeneration;
        status = ControlPointResolveStatus::UNRESOLVED_REFERENCE;
        return nullptr;
    }
    reference.id = target->GetID();
    reference.sceneGeneration = sceneGeneration;
    return target;
}

/// @brief 無効なオブジェクト・重複した対象・無効な変換を拒否する。
bool CheckTargetState(const GameObject& target, bool requireTargetPointMarker,
                      std::unordered_set<uint64_t>& targetIds, ControlPointResolveStatus& status)
{
    if (!target.activeInHierarchy()) {
        status = ControlPointResolveStatus::INACTIVE_TARGET;
        return false;
    }
    if (requireTargetPointMarker) {
        const EntityID targetId = target.GetID();
        const uint64_t key = (static_cast<uint64_t>(targetId.generation) << 32) | targetId.index;
        if (!targetIds.insert(key).second) {
            status = ControlPointResolveStatus::DUPLICATE_TARGET;
            return false;
        }
    }
    if (!IsFiniteTransform(target.transform, true)) {
        status = ControlPointResolveStatus::INVALID_TARGET_TRANSFORM;
        return false;
    }
    return true;
}

/// @brief 点のマーカーが必要なら、その有無を確かめて登録寿命を取得する。不要なら 0。
bool ReadTargetLifetime(Scene& scene, GameObject& target, bool requireTargetPointMarker,
                        uint64_t& targetLifetime, ControlPointResolveStatus& status)
{
    targetLifetime = 0;
    if (!requireTargetPointMarker) {
        return true;
    }
    if (!target.GetComponent<TargetPointComponent>()) {
        status = ControlPointResolveStatus::MISSING_TARGET_POINT;
        return false;
    }
    targetLifetime = scene.GetComponentLifetime<TargetPointComponent>(target.GetID());
    if (targetLifetime == 0) {
        status = ControlPointResolveStatus::MISSING_TARGET_POINT;
        return false;
    }
    return true;
}

/// @brief 位置・姿勢・所有者から見たローカル座標を記録する。
bool MakeResolvedPoint(const GameObject& owner, const GameObject& target, uint32_t stableId,
                       uint64_t targetLifetime, ResolvedControlPoint& point, ControlPointResolveStatus& status)
{
    point.stableId = stableId;
    point.targetId = target.GetID();
    point.targetLifetime = targetLifetime;
    point.worldPosition = target.transform.worldPosition;
    point.worldRotation = target.transform.worldRotation;
    point.worldScale = target.transform.worldScale;
    if (!OwnerLocalPosition(owner, target, point.ownerLocalPosition)) {
        status = ControlPointResolveStatus::INVALID_TARGET_TRANSFORM;
        return false;
    }
    return true;
}

/// @brief 点の内容を署名へ混ぜる。
void HashResolvedPoint(uint64_t& signature, const std::string& guid, const ResolvedControlPoint& point)
{
    HashValue(signature, point.stableId);
    HashString(signature, guid);
    HashValue(signature, point.targetId.index);
    HashValue(signature, point.targetId.generation);
    HashValue(signature, point.targetLifetime);
    HashVector(signature, point.ownerLocalPosition);
    HashVector(signature, point.worldPosition);
    HashQuaternion(signature, point.worldRotation);
    HashVector(signature, point.worldScale);
}

} // namespace

bool ResolveControlPointBindings(const ControlPointOwnerRef& ownerRef,
                                 std::span<const ControlPointBinding> bindings,
                                 bool requireTargetPointMarker,
                                 std::vector<ResolvedControlPoint>& out,
                                 ControlPointResolveStatus& status,
                                 uint64_t& signature)
{
    Scene& scene = ownerRef.scene;
    const EntityID ownerId = ownerRef.ownerId;
    status = ControlPointResolveStatus::SUCCESS;
    signature = 0;

    GameObject* owner = FindValidOwner(scene, ownerId, bindings.size(), status);
    if (!owner) {
        return false;
    }

    const uint64_t sceneGeneration = scene.GetRenderSceneGeneration();
    GuidLookup lookup;
    if (!CheckBindingsAndPrepareLookup(scene, bindings, sceneGeneration, lookup, status)) {
        return false;
    }
    CollectGuidLookup(scene, lookup);

    std::vector<ResolvedControlPoint> resolved;
    resolved.reserve(bindings.size());
    std::unordered_set<uint64_t> targetIds;
    if (requireTargetPointMarker) {
        targetIds.reserve(bindings.size());
    }
    uint64_t currentSignature = FNV_OFFSET;
    HashValue(currentSignature, sceneGeneration);
    HashValue(currentSignature, ownerId.index);
    HashValue(currentSignature, ownerId.generation);
    HashValue(currentSignature, static_cast<uint64_t>(bindings.size()));

    // 各対象を検証し、位置・姿勢の値と、次回の変更判定に使う署名を同じ順序で作る。
    for (const ControlPointBinding& binding : bindings) {
        const ObjectReference& reference = *binding.target;
        GameObject* target = FindBindingTarget(scene, reference, sceneGeneration, lookup, status);
        if (!target || !CheckTargetState(*target, requireTargetPointMarker, targetIds, status)) {
            return false;
        }
        uint64_t targetLifetime = 0;
        ResolvedControlPoint point;
        if (!ReadTargetLifetime(scene, *target, requireTargetPointMarker, targetLifetime, status)
            || !MakeResolvedPoint(*owner, *target, binding.stableId, targetLifetime, point, status)) {
            return false;
        }
        resolved.push_back(point);
        HashResolvedPoint(currentSignature, reference.guid, point);
    }

    if (currentSignature == 0) {
        currentSignature = 1;
    }

    // すべての参照が解決したところで、呼び出し側の点列と署名を置き換える。
    out = std::move(resolved);
    signature = currentSignature;
    return true;
}

}
