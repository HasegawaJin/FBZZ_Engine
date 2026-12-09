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
} // namespace

std::optional<ManagedBridgeStatus> RunRagdollControls(RagdollComponent& row,GameObject& target,GameObject* related,
    RagdollSelector selector,int64_t integer,std::span<const float> values,std::span<const std::string> text,ManagedServiceResult& output)
{
    const auto args = [&](size_t floatCount, size_t stringCount = 0, int integerMode = 0, bool allowRelated = false) {
        // 操作ごとの引数の個数と、整数欄に指定できる値域を検証する。
        if (values.size() != floatCount || text.size() != stringCount) {
            return false;
        }
        const bool invalidInteger = integer < 0 || (integerMode == 0 && integer != 0)
            || (integerMode == 1 && integer > 1) || (integerMode == 2 && integer > INT32_MAX);
        if (invalidInteger) {
            return false;
        }

        // 名前は空文字や埋め込み終端を認めず、関連オブジェクトは同じシーンの現在の個体に限る。
        for (const auto& name : text) {
            if (name.empty() || name.find('\0') != std::string::npos) {
                return false;
            }
        }
        return !related || (allowRelated && related->GetScene() == target.GetScene()
            && target.GetScene()->GetGameObject(related->GetID()) == related);
    };
    const auto v3 = [&](size_t i = 0) { return math::Vector3{values[i], values[i + 1], values[i + 2]}; };
    auto* c=row.runtime.rig ? &row.runtime.rig->Controls() : nullptr;
    switch(selector) {
    // ボディの状態の読み取りと、目標姿勢の設定・解除。
    case RagdollSelector::GET_BODY_STATE: {
        if(!args(0,1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto s=c ? c->BodyState(text[0]) : RagdollBodyState{};
        output.integer=(s.valid?1:0)|(s.supported?2:0);
        output.values={s.mass,static_cast<float>(s.contacts),s.position.x,s.position.y,s.position.z,
            s.rotation.x,s.rotation.y,s.rotation.z,s.rotation.w,s.velocity.x,s.velocity.y,s.velocity.z,
            s.angularVelocity.x,s.angularVelocity.y,s.angularVelocity.z};
            break;
    }
    case RagdollSelector::SET_BODY_TARGET: {
        if(!args(15,1,1)||values[13]<0||values[13]>1||values[14]<0||values[14]>1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        RagdollBodyTarget a;
        a.space=integer ? RagdollDriveSpace::WORLD : RagdollDriveSpace::PARENT;
        a.position=v3();
        a.rotation={values[3],values[4],values[5],values[6]};
        a.velocity=v3(7);
        a.angularVelocity=v3(10);
        if(a.rotation.Length()<=math::EPSILON||!std::isfinite(a.rotation.Length())) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        a.positionWeight=values[13];
        a.rotationWeight=values[14];
        output.integer=c&&c->SetTarget(text[0],a);
        break;
    }
    case RagdollSelector::CLEAR_BODY_TARGET:
    // 掴みの解除と、ボディへの力・衝撃・トルクの適用。
    case RagdollSelector::RELEASE_GRAB:
        if(!args(0,1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer=c&&(selector==RagdollSelector::CLEAR_BODY_TARGET ? c->ClearTarget(text[0]) : c->Release(text[0]));
        break;
    case RagdollSelector::APPLY_BODY_IMPULSE:
    case RagdollSelector::APPLY_BODY_FORCE: {
        const bool force=selector==RagdollSelector::APPLY_BODY_FORCE;
        if(!args((integer?6:3)+(force?1:0),1,1)||(force&&values.back()<=0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto point=integer ? v3(3) : math::Vector3::ZERO;
        output.integer=c&&(force ? c->Force(text[0],v3(),values.back(),integer ? &point : nullptr)
            : c->Impulse(text[0],v3(),integer ? &point : nullptr));
            break;
    }
    case RagdollSelector::APPLY_BODY_TORQUE:
    case RagdollSelector::APPLY_BODY_ANGULAR_IMPULSE:
        if(!args(selector==RagdollSelector::APPLY_BODY_TORQUE?4:3,1)||(selector==RagdollSelector::APPLY_BODY_TORQUE&&values[3]<=0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer=c&&(selector==RagdollSelector::APPLY_BODY_TORQUE ? c->Torque(text[0],v3(),values[3]) : c->AngularImpulse(text[0],v3()));
        break;
    // バランス状態の読み取り。
    case RagdollSelector::GET_BALANCE_STATE: {
        if(!args(2)||values[0]<0||values[1]<0||values[1]>1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto s=c ? c->Balance(values[0],values[1]) : RagdollBalanceState{};
        output.integer=(s.valid?1:0)|(s.hasSupport?2:0)|(s.captureValid?4:0);
        output.values={s.mass,static_cast<float>(s.contacts),s.centerMargin,s.captureMargin,s.gravity,s.height,
            s.center.x,s.center.y,s.center.z,s.velocity.x,s.velocity.y,s.velocity.z,
            s.supportPoint.x,s.supportPoint.y,s.supportPoint.z,s.supportNormal.x,s.supportNormal.y,s.supportNormal.z,
            s.supportVelocity.x,s.supportVelocity.y,s.supportVelocity.z,s.capturePoint.x,s.capturePoint.y,s.capturePoint.z};
            break;
    }
    // ワールド上の点またはボディの掴み。
    case RagdollSelector::GRAB_WORLD:
    case RagdollSelector::GRAB_BODY: {
        const bool body=selector==RagdollSelector::GRAB_BODY;
        if(!args(10,body?2:1,1,body)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        for(size_t i=3;i<values.size();++i)if(values[i]<0)return ManagedBridgeStatus::INVALID_ARGUMENT;
        if(values[3]<=0||values[5]<=0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        physics::RigidBody* other=nullptr;
        if(body) {
            if(!related||!related->activeInHierarchy()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            uint64_t expected = 0, current = 0;
            bool exists = false;
            const auto parsed=std::from_chars(text[1].data(),text[1].data()+text[1].size(),expected);
            if(parsed.ec!=std::errc{}||parsed.ptr!=text[1].data()+text[1].size()||expected==0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const auto kind=1U;
            const auto status=ManagedObjectControls::Component(*related,kind,ManagedBridgeOp::COMPONENT_READ,exists,&current);
            auto* rb=ManagedObjectControls::IsPendingComponentRemoval(*related,kind) ? nullptr : related->GetComponent<RigidBodyComponent>();
            if(status!=ManagedBridgeStatus::OK||!exists||current!=expected||!rb||!rb->enabled||!rb->rigidBody) {
                return ManagedBridgeStatus::NOT_FOUND;
            }
            other=rb->rigidBody.get();
        }
        physics::XPBDGripSettings s;
        s.frequency = values[3];
        s.dampingRatio = values[4];
        s.maxForce = values[5];
        s.maxTorque = values[6];
        s.breakForce = values[7];
        s.breakDistance = values[8];
        s.maxReach = values[9];
        s.constrainRotation = integer != 0;
        output.integer=c&&row.enabled&&target.activeInHierarchy()&&row.phase!=RagdollPhase::Idle&&c->Grab(text[0],other,v3(),s);
        break;
    }
    // 全掴みと全目標の解除、掴み・接触・駆動・名前の読み取り。
    case RagdollSelector::RELEASE_ALL_GRABS:
    case RagdollSelector::CLEAR_BODY_TARGETS:
        if(!args(0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (c) {
            if (selector == RagdollSelector::RELEASE_ALL_GRABS) {
                c->ReleaseAll();
            } else {
                c->ClearTargets();
            }
        }
        break;
    case RagdollSelector::GET_GRAB_STATE: {
        if(!args(0,1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto s=c ? c->GrabState(text[0]) : RagdollGrabState{};
        output.integer=static_cast<int64_t>(s.status);
        output.values={s.anchor.x,s.anchor.y,s.anchor.z,s.target.x,s.target.y,s.target.z,s.force};
        break;
    }
    case RagdollSelector::GET_BODY_CONTACT: {
        if(!args(0,1,2)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto s=c ? c->Contact(text[0],static_cast<int>(integer)) : RagdollBodyContact{};
        output.integer=(s.valid?1:0)|(s.self?2:0)|(s.dynamic?4:0);
        output.values = {s.point.x, s.point.y, s.point.z, s.normal.x, s.normal.y, s.normal.z,
            s.otherVelocity.x, s.otherVelocity.y, s.otherVelocity.z, s.penetration};
        output.text = {s.otherBone};
        break;
    }
    case RagdollSelector::GET_BODY_DRIVE: {
        if(!args(0,1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        RagdollBodyDrive s;
        const bool valid = c && c->BodyDrive(text[0], s);
        output.integer=(valid?1:0)|(s.enabled?2:0)|(s.space==RagdollDriveSpace::WORLD?4:0);
        output.values={s.linearFrequency,s.angularFrequency,s.linearDampingRatio,s.angularDampingRatio,s.maxForce,s.maxTorque,s.targetVelocityMultiplier};
        break;
    }
    case RagdollSelector::GET_BODY_NAME:
        if(!args(0,0,2)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.text={c ? c->BodyName(static_cast<int>(integer)) : std::string{}};
        break;
    // 駆動プロファイルの適用。
    case RagdollSelector::APPLY_DRIVE_PROFILE: {
        if (text.size() > RAGDOLL_DRIVE_PROFILE_MAX_BODIES
            || !args(1 + text.size() * RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS, text.size())
            || !std::isfinite(values[0]) || values[0] < 0.0f) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        std::vector<RagdollBodyDriveEntry> entries;
        entries.reserve(text.size());
        for (std::size_t index = 0; index < text.size(); ++index) {
            auto& entry = entries.emplace_back();
            entry.bone = text[index];
            if (!DecodeDriveProfileEntry(values.subspan(1 + index * RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS,
                    RAGDOLL_DRIVE_PROFILE_ENTRY_FLOATS), entry.patch)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
        }
        output.integer = row.runtime.rig && row.runtime.rig->ApplyDriveProfile(entries, values[0]);
        if (output.integer) {
            row.runtime.driveProfile = std::move(entries);
        }
        break;
    }
    default:
        return std::nullopt;
    }
    return ManagedBridgeStatus::OK;
}
}
