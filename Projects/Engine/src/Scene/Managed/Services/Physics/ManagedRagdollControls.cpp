/// @file    ManagedRagdollControls.cpp
/// @brief   ラグドール操作APIの入力検証と値応答。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#include "ManagedRagdollControls.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Ragdoll/RagdollControls.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <charconv>
#include <cmath>
namespace fbzz::scene::managed_detail {
namespace {
bool DecodeDriveProfileEntry(std::span<const float> values, RagdollBodyDrivePatch& patch)
{
    const float flags = values[0];
    if (flags < 0.0f || flags > 511.0f || flags != std::floor(flags)) {
        return false;
    }
    const auto mask = static_cast<uint32_t>(flags);
    if ((mask & 1U) != 0) {
        if (values[1] != 0.0f && values[1] != 1.0f) {
            return false;
        }
        patch.enabled = values[1] != 0.0f;
    }
    if ((mask & 2U) != 0) {
        if (values[2] != 0.0f && values[2] != 1.0f) {
            return false;
        }
        patch.space = values[2] == 0.0f ? RagdollDriveSpace::PARENT : RagdollDriveSpace::WORLD;
    }
    constexpr std::optional<float> RagdollBodyDrivePatch::* FIELDS[] = {
        &RagdollBodyDrivePatch::linearFrequency, &RagdollBodyDrivePatch::angularFrequency,
        &RagdollBodyDrivePatch::linearDampingRatio, &RagdollBodyDrivePatch::angularDampingRatio,
        &RagdollBodyDrivePatch::maxForce, &RagdollBodyDrivePatch::maxTorque, &RagdollBodyDrivePatch::targetVelocityMultiplier
    };
    for (std::size_t index = 0; index < std::size(FIELDS); ++index) {
        if ((mask & (1U << (index + 2))) == 0) {
            continue;
        }
        const float value = values[index + 3];
        if (!std::isfinite(value) || value < 0.0f) {
            return false;
        }
        patch.*FIELDS[index] = value;
    }
    return true;
}
/// 操作が使う引数の検証と、Ragdoll の操作口 (リグが無ければ nullptr) を束ねる。
struct RagdollControlCall {
    RagdollComponent& row;
    const RagdollControlInput& in;
    ManagedServiceResult& output;
    RagdollControls* controls;

    /// 操作ごとの引数の個数と、整数欄に指定できる値域・名前・関連オブジェクトを検証する。
    bool Args(size_t floatCount, size_t stringCount = 0, int integerMode = 0, bool allowRelated = false) const
    {
        if (in.values.size() != floatCount || in.text.size() != stringCount) {
            return false;
        }
        if (!IsIntegerInRange(in.integer, integerMode) || !AreNamesValid(in.text)) {
            return false;
        }
        return !in.related || (allowRelated && IsCurrentObjectOfScene(*in.related, in.target));
    }
    math::Vector3 V3(size_t first = 0) const
    {
        return math::Vector3{in.values[first], in.values[first + 1], in.values[first + 2]};
    }
    const std::string& Bone() const { return in.text[0]; }
    float Value(size_t index) const { return in.values[index]; }

    /// 整数欄の値域。mode 0 は 0 のみ、1 は 0 か 1、2 は int の範囲。
    static bool IsIntegerInRange(int64_t integer, int integerMode)
    {
        const bool invalid = integer < 0 || (integerMode == 0 && integer != 0)
            || (integerMode == 1 && integer > 1) || (integerMode == 2 && integer > INT32_MAX);
        return !invalid;
    }
    /// 名前は空文字や埋め込み終端を認めない。
    static bool AreNamesValid(std::span<const std::string> text)
    {
        for (const auto& name : text) {
            if (name.empty() || name.find('\0') != std::string::npos) {
                return false;
            }
        }
        return true;
    }
    /// 関連オブジェクトは、対象と同じシーンの現在の個体に限る。
    static bool IsCurrentObjectOfScene(GameObject& related, GameObject& target)
    {
        return related.GetScene() == target.GetScene() && target.GetScene()->GetGameObject(related.GetID()) == &related;
    }
};

/// ボディの状態を読み取る。
ManagedBridgeStatus RunGetBodyState(RagdollControlCall& call)
{
    if (!call.Args(0, 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto s = call.controls ? call.controls->BodyState(call.Bone()) : RagdollBodyState{};
    call.output.integer = (s.valid ? 1 : 0) | (s.supported ? 2 : 0);
    call.output.values = {s.mass, static_cast<float>(s.contacts), s.position.x, s.position.y, s.position.z,
        s.rotation.x, s.rotation.y, s.rotation.z, s.rotation.w, s.velocity.x, s.velocity.y, s.velocity.z,
        s.angularVelocity.x, s.angularVelocity.y, s.angularVelocity.z};
    return ManagedBridgeStatus::OK;
}

/// ボディの目標姿勢を設定する。values は [位置 3, 回転 4, 速度 3, 角速度 3, 位置の重み, 回転の重み]。
ManagedBridgeStatus RunSetBodyTarget(RagdollControlCall& call)
{
    if (!call.Args(15, 1, 1) || call.Value(13) < 0 || call.Value(13) > 1 || call.Value(14) < 0 || call.Value(14) > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    RagdollBodyTarget target;
    target.space = call.in.integer ? RagdollDriveSpace::WORLD : RagdollDriveSpace::PARENT;
    target.position = call.V3();
    target.rotation = {call.Value(3), call.Value(4), call.Value(5), call.Value(6)};
    target.velocity = call.V3(7);
    target.angularVelocity = call.V3(10);
    if (target.rotation.Length() <= math::EPSILON || !std::isfinite(target.rotation.Length())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    target.positionWeight = call.Value(13);
    target.rotationWeight = call.Value(14);
    call.output.integer = call.controls && call.controls->SetTarget(call.Bone(), target);
    return ManagedBridgeStatus::OK;
}

/// 目標の解除 (clearTarget が true) か、掴みの解除。
ManagedBridgeStatus RunClearOrRelease(RagdollControlCall& call, bool clearTarget)
{
    if (!call.Args(0, 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    call.output.integer = call.controls && (clearTarget ? call.controls->ClearTarget(call.Bone()) : call.controls->Release(call.Bone()));
    return ManagedBridgeStatus::OK;
}

/// ボディへの外力 (force が true) または衝撃を適用する。整数欄が 0 以外なら作用点を values の後ろに続ける。
ManagedBridgeStatus RunApplyForce(RagdollControlCall& call, bool force)
{
    const bool hasPoint = call.in.integer != 0;
    if (!call.Args((hasPoint ? 6 : 3) + (force ? 1 : 0), 1, 1) || (force && call.in.values.back() <= 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto point = hasPoint ? call.V3(3) : math::Vector3::ZERO;
    const math::Vector3* pointer = hasPoint ? &point : nullptr;
    if (force) {
        call.output.integer = call.controls && call.controls->Force(call.Bone(), call.V3(), call.in.values.back(), pointer);
    } else {
        call.output.integer = call.controls && call.controls->Impulse(call.Bone(), call.V3(), pointer);
    }
    return ManagedBridgeStatus::OK;
}

/// ボディへのトルク (torque が true) または角撃力を適用する。
ManagedBridgeStatus RunApplyTorque(RagdollControlCall& call, bool torque)
{
    if (!call.Args(torque ? 4 : 3, 1) || (torque && call.Value(3) <= 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    call.output.integer = call.controls
        && (torque ? call.controls->Torque(call.Bone(), call.V3(), call.Value(3)) : call.controls->AngularImpulse(call.Bone(), call.V3()));
    return ManagedBridgeStatus::OK;
}

/// バランス状態を読み取る。
ManagedBridgeStatus RunGetBalanceState(RagdollControlCall& call)
{
    if (!call.Args(2) || call.Value(0) < 0 || call.Value(1) < 0 || call.Value(1) > 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto s = call.controls ? call.controls->Balance(call.Value(0), call.Value(1)) : RagdollBalanceState{};
    call.output.integer = (s.valid ? 1 : 0) | (s.hasSupport ? 2 : 0) | (s.captureValid ? 4 : 0);
    call.output.values = {s.mass, static_cast<float>(s.contacts), s.centerMargin, s.captureMargin, s.gravity, s.height,
        s.center.x, s.center.y, s.center.z, s.velocity.x, s.velocity.y, s.velocity.z,
        s.supportPoint.x, s.supportPoint.y, s.supportPoint.z, s.supportNormal.x, s.supportNormal.y, s.supportNormal.z,
        s.supportVelocity.x, s.supportVelocity.y, s.supportVelocity.z, s.capturePoint.x, s.capturePoint.y, s.capturePoint.z};
    return ManagedBridgeStatus::OK;
}

/// 掴む相手のボディを関連オブジェクトから解決する。期待する識別子と現在の Component が一致し、有効な RigidBody を持つことが条件。
ManagedBridgeStatus ResolveGrabBody(const RagdollControlCall& call, physics::RigidBody*& other)
{
    GameObject* related = call.in.related;
    if (!related || !related->activeInHierarchy()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const std::string& expectedText = call.in.text[1];
    uint64_t expected = 0;
    uint64_t current = 0;
    bool exists = false;
    const auto parsed = std::from_chars(expectedText.data(), expectedText.data() + expectedText.size(), expected);
    if (parsed.ec != std::errc{} || parsed.ptr != expectedText.data() + expectedText.size() || expected == 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto kind = 1U;
    const auto status = ManagedObjectControls::Component(*related, kind, ManagedBridgeOp::COMPONENT_READ, exists, &current);
    auto* rb = ManagedObjectControls::IsPendingComponentRemoval(*related, kind) ? nullptr : related->GetComponent<RigidBodyComponent>();
    if (status != ManagedBridgeStatus::OK || !exists || current != expected || !rb || !rb->enabled || !rb->rigidBody) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    other = rb->rigidBody.get();
    return ManagedBridgeStatus::OK;
}

/// ワールド上の点 (body が false) またはボディを掴む。values は [点 3, 周波数, 減衰比, 最大力, 最大トルク, 破断力, 破断距離, 最大到達距離]。
ManagedBridgeStatus RunGrab(RagdollControlCall& call, bool body)
{
    if (!call.Args(10, body ? 2 : 1, 1, body)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    for (size_t index = 3; index < call.in.values.size(); ++index) {
        if (call.Value(index) < 0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    if (call.Value(3) <= 0 || call.Value(5) <= 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    physics::RigidBody* other = nullptr;
    if (body) {
        const ManagedBridgeStatus bodyStatus = ResolveGrabBody(call, other);
        if (bodyStatus != ManagedBridgeStatus::OK) {
            return bodyStatus;
        }
    }
    physics::XPBDGripSettings settings;
    settings.frequency = call.Value(3);
    settings.dampingRatio = call.Value(4);
    settings.maxForce = call.Value(5);
    settings.maxTorque = call.Value(6);
    settings.breakForce = call.Value(7);
    settings.breakDistance = call.Value(8);
    settings.maxReach = call.Value(9);
    settings.constrainRotation = call.in.integer != 0;
    const RagdollComponent& row = call.row;
    call.output.integer = call.controls && row.enabled && call.in.target.activeInHierarchy() && row.phase != RagdollPhase::Idle
        && call.controls->Grab(call.Bone(), other, call.V3(), settings);
    return ManagedBridgeStatus::OK;
}

/// 全掴みの解除 (releaseGrabs が true) か、全目標の解除。
ManagedBridgeStatus RunReleaseAll(RagdollControlCall& call, bool releaseGrabs)
{
    if (!call.Args(0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!call.controls) {
        return ManagedBridgeStatus::OK;
    }
    if (releaseGrabs) {
        call.controls->ReleaseAll();
    } else {
        call.controls->ClearTargets();
    }
    return ManagedBridgeStatus::OK;
}

/// 掴みの状態を読み取る。
ManagedBridgeStatus RunGetGrabState(RagdollControlCall& call)
{
    if (!call.Args(0, 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto s = call.controls ? call.controls->GrabState(call.Bone()) : RagdollGrabState{};
    call.output.integer = static_cast<int64_t>(s.status);
    call.output.values = {s.anchor.x, s.anchor.y, s.anchor.z, s.target.x, s.target.y, s.target.z, s.force};
    return ManagedBridgeStatus::OK;
}

/// 接触の状態を読み取る。整数欄は接触の番号。
ManagedBridgeStatus RunGetBodyContact(RagdollControlCall& call)
{
    if (!call.Args(0, 1, 2)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const auto s = call.controls ? call.controls->Contact(call.Bone(), static_cast<int>(call.in.integer)) : RagdollBodyContact{};
    call.output.integer = (s.valid ? 1 : 0) | (s.self ? 2 : 0) | (s.dynamic ? 4 : 0);
    call.output.values = {s.point.x, s.point.y, s.point.z, s.normal.x, s.normal.y, s.normal.z,
        s.otherVelocity.x, s.otherVelocity.y, s.otherVelocity.z, s.penetration};
    call.output.text = {s.otherBone};
    return ManagedBridgeStatus::OK;
}

/// ボディの駆動設定を読み取る。
ManagedBridgeStatus RunGetBodyDrive(RagdollControlCall& call)
{
    if (!call.Args(0, 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    RagdollBodyDrive s;
    const bool valid = call.controls && call.controls->BodyDrive(call.Bone(), s);
    call.output.integer = (valid ? 1 : 0) | (s.enabled ? 2 : 0) | (s.space == RagdollDriveSpace::WORLD ? 4 : 0);
    call.output.values = {s.linearFrequency, s.angularFrequency, s.linearDampingRatio, s.angularDampingRatio,
        s.maxForce, s.maxTorque, s.targetVelocityMultiplier};
    return ManagedBridgeStatus::OK;
}

/// 整数欄の番号のボディ名を読み取る。
ManagedBridgeStatus RunGetBodyName(RagdollControlCall& call)
{
    if (!call.Args(0, 0, 2)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    call.output.text = {call.controls ? call.controls->BodyName(static_cast<int>(call.in.integer)) : std::string{}};
    return ManagedBridgeStatus::OK;
}

/// 駆動プロファイルを適用する。values は [全体の倍率, ボーンごとの 10 値 ...]、text はボーン名。
ManagedBridgeStatus RunApplyDriveProfile(RagdollControlCall& call)
{
    const auto& values = call.in.values;
    const auto& text = call.in.text;
    if (text.size() > RAGDOLL_DRIVE_PROFILE_MAX_BODIES
        || !call.Args(1 + text.size() * RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS, text.size())
        || !std::isfinite(values[0]) || values[0] < 0.0f) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    std::vector<RagdollBodyDriveEntry> entries;
    entries.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        auto& entry = entries.emplace_back();
        entry.bone = text[index];
        const auto entryValues = values.subspan(1 + index * RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS, RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS);
        if (!DecodeDriveProfileEntry(entryValues, entry.patch)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    RagdollComponent& row = call.row;
    call.output.integer = row.runtime.rig && row.runtime.rig->ApplyDriveProfile(entries, values[0]);
    if (call.output.integer) {
        row.runtime.driveProfile = std::move(entries);
    }
    return ManagedBridgeStatus::OK;
}
} // namespace

std::optional<ManagedBridgeStatus> RunRagdollControls(RagdollComponent& row, const RagdollControlInput& input,
    RagdollSelector selector, ManagedServiceResult& output)
{
    RagdollControlCall call{row, input, output, row.runtime.rig ? &row.runtime.rig->Controls() : nullptr};
    switch (selector) {
    // ボディの状態の読み取りと、目標姿勢の設定・解除。
    case RagdollSelector::GET_BODY_STATE:
        return RunGetBodyState(call);
    case RagdollSelector::SET_BODY_TARGET:
        return RunSetBodyTarget(call);
    case RagdollSelector::CLEAR_BODY_TARGET:
    case RagdollSelector::RELEASE_GRAB:
        return RunClearOrRelease(call, selector == RagdollSelector::CLEAR_BODY_TARGET);
    // ボディへの力・衝撃・トルクの適用。
    case RagdollSelector::APPLY_BODY_IMPULSE:
    case RagdollSelector::APPLY_BODY_FORCE:
        return RunApplyForce(call, selector == RagdollSelector::APPLY_BODY_FORCE);
    case RagdollSelector::APPLY_BODY_TORQUE:
    case RagdollSelector::APPLY_BODY_ANGULAR_IMPULSE:
        return RunApplyTorque(call, selector == RagdollSelector::APPLY_BODY_TORQUE);
    // バランス状態の読み取りと、ワールド上の点またはボディの掴み。
    case RagdollSelector::GET_BALANCE_STATE:
        return RunGetBalanceState(call);
    case RagdollSelector::GRAB_WORLD:
    case RagdollSelector::GRAB_BODY:
        return RunGrab(call, selector == RagdollSelector::GRAB_BODY);
    // 全掴みと全目標の解除、掴み・接触・駆動・名前の読み取り。
    case RagdollSelector::RELEASE_ALL_GRABS:
    case RagdollSelector::CLEAR_BODY_TARGETS:
        return RunReleaseAll(call, selector == RagdollSelector::RELEASE_ALL_GRABS);
    case RagdollSelector::GET_GRAB_STATE:
        return RunGetGrabState(call);
    case RagdollSelector::GET_BODY_CONTACT:
        return RunGetBodyContact(call);
    case RagdollSelector::GET_BODY_DRIVE:
        return RunGetBodyDrive(call);
    case RagdollSelector::GET_BODY_NAME:
        return RunGetBodyName(call);
    // 駆動プロファイルの適用。
    case RagdollSelector::APPLY_DRIVE_PROFILE:
        return RunApplyDriveProfile(call);
    default:
        return std::nullopt;
    }
}
}
