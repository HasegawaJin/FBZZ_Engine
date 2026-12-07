/// @file    ManagedComponentServices.cpp
/// @brief   公開 runtime Component の入力を検証し既存 row/proxy に接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedComponentServices.hpp"
#include "ManagedServicesBridge.hpp"
#include "../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptIKProxy.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptMotionWarpProxy.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptSpringBoneProxy.hpp>
#include <Engine/Scene/ScriptProxy/Environment/ScriptFlowFieldProxy.hpp>
#include <Engine/Scene/ScriptProxy/Navigation/ScriptPatrolProxy.hpp>
#include <Engine/Scene/ScriptProxy/Physics/ScriptRagdollProxy.hpp>
#include <Engine/Scene/ScriptProxy/Runtime/ScriptGameplayProxy.hpp>
#include <Engine/Scene/Components/Animation/MotionWarpComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include "Physics/ManagedRagdollControls.hpp"
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/Components/UI/UIAnimator.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Geometry/SplineComponents.hpp>
#include <Engine/Scene/Components/Camera/CameraRigComponents.hpp>
#include <Engine/Scene/Components/Audio/AudioSpatialComponents.hpp>
#include <Engine/Scene/Fields/FlowField.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
namespace fbzz::scene::managed_detail {
namespace {
enum class IntegerMode { ZERO, FLAG, SIGNED, INDEX, MASK };
constexpr size_t ANY_TEXT = std::numeric_limits<size_t>::max();
bool Integer(int64_t value, IntegerMode mode)
{
    switch (mode) {
    case IntegerMode::ZERO: return value == 0;
    case IntegerMode::FLAG: return value == 0 || value == 1;
    case IntegerMode::SIGNED: return value >= INT32_MIN && value <= INT32_MAX;
    case IntegerMode::INDEX: return value >= 0 && value <= INT32_MAX;
    case IntegerMode::MASK: return value >= 0 && value <= UINT32_MAX;
    }
    return false;
}
template<typename T>
T* Row(GameObject& target, ManagedNativeComponentKind kind)
{
    return ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(kind))
        ? nullptr : target.GetComponent<T>();
}
bool Names(std::span<const std::string> names)
{ return std::all_of(names.begin(), names.end(), [](const std::string& value) { return !value.empty() && value.find('\0') == std::string::npos; }); }
} // namespace
bool IsComponentServiceRead(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_MOTION_WARP: return selector == 0 || (selector >= 2 && selector <= 4) || selector == 12 || selector == 13;
    case ManagedBridgeOp::SERVICE_IK: return selector == 0 || selector == 2 || selector == 3 || selector == 5 || selector == 10 || selector == 12;
    case ManagedBridgeOp::SERVICE_RAGDOLL: return selector == 0 || (selector >= 2 && selector <= 12)
        || selector==50 || selector==56 || selector==61 || selector==62 || selector==65 || selector==66;
    case ManagedBridgeOp::SERVICE_SPRING_BONE: return selector == 0 || selector == 3 || selector == 4 || selector == 6;
    case ManagedBridgeOp::SERVICE_UI_ANIMATOR: return selector == 0 || selector == 2;
    case ManagedBridgeOp::SERVICE_PATROL: return selector == 0 || selector == 2 || selector == 3 || selector == 4 || selector == 6 || selector == 12;
    case ManagedBridgeOp::SERVICE_SPLINE_FOLLOWER: return selector == 0 || selector == 2 || selector == 3 || selector == 5 || selector == 9 || selector == 11 || selector == 13 || selector == 15;
    case ManagedBridgeOp::SERVICE_CAMERA_SHAKE: return selector == 0 || selector == 2 || selector == 3 || selector == 7 || selector == 8;
    case ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA: return selector == 0 || selector == 2 || selector == 3 || selector == 5 || selector == 7;
    case ManagedBridgeOp::SERVICE_AUDIO_MIXER_SEND: return selector == 0 || selector == 2 || selector == 3;
    case ManagedBridgeOp::SERVICE_FLOW_FIELD: return selector % 2 == 0 && selector <= 16;
    default: return false;
    }
}
ManagedBridgeStatus RunComponentServices(Scene& scene, Script& view, GameObject& target, GameObject* related,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> values,
    std::span<const std::string> text, ManagedServiceResult& result, bool fixedUpdate)
{
    if (request.flags > 1 || !std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    if (read != IsComponentServiceRead(request.op, request.index)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!read && request.op == ManagedBridgeOp::SERVICE_RAGDOLL && (!fixedUpdate || !Script::IsInPlayMode())) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const bool editVisual = request.op == ManagedBridgeOp::SERVICE_UI_ANIMATOR || request.op == ManagedBridgeOp::SERVICE_FLOW_FIELD
        || request.op == ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA;
    if (!read && !editVisual && !Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const auto args = [&](size_t floats, size_t strings = 0, IntegerMode mode = IntegerMode::ZERO, bool allowRelated = false) {
        return values.size() == floats && (strings == ANY_TEXT || text.size() == strings) && Integer(integer, mode)
            && (!related || (allowRelated && related->GetScene() == &scene && scene.GetGameObject(related->GetID()) == related));
    };
    const auto v3 = [&](size_t offset = 0) { return math::Vector3{values[offset], values[offset + 1], values[offset + 2]}; };
    ManagedServiceResult output;
    switch (request.op) {
    case ManagedBridgeOp::SERVICE_MOTION_WARP: {
        auto* row = Row<MotionWarpComponent>(target, ManagedNativeComponentKind::MOTION_WARP);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (request.index) {
        case 0: case 2: case 3: case 4: case 12: case 13:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 0) {
                output.integer = row->enabled;
            }
            if (request.index == 2) {
                output.integer = ScriptProxyFor<ScriptMotionWarpProxy>(view).IsWarping();
            }
            if (request.index == 3) {
                output.values = {ScriptProxyFor<ScriptMotionWarpProxy>(view).GetRemainingTime()};
            }
            if (request.index == 4) {
                output.values = {ScriptProxyFor<ScriptMotionWarpProxy>(view).GetRemainingDistance()};
            }
            if (request.index == 12) {
                output.object = ScriptProxyFor<ScriptMotionWarpProxy>(view).GetTargetPoint();
            }
            if (request.index == 13) {
                const auto mode = ScriptProxyFor<ScriptMotionWarpProxy>(view).GetTargetPointMode();
                if (mode != MotionWarpPointMode::CAPTURED && mode != MotionWarpPointMode::LIVE) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.integer = static_cast<int64_t>(mode);
            }
            break;
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).SetEnabled(integer != 0); break;
        case 5:
            if (!args(4) || values[3] <= 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).WarpTo(v3(), values[3]); break;
        case 6: {
            if (!args(8) || values[7] <= 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const math::Quaternion rotation{values[3], values[4], values[5], values[6]};
            const float length = rotation.Length();
            if (!std::isfinite(length) || length <= math::EPSILON) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).WarpToPose(v3(), rotation, values[7]); break;
        }
        case 7:
            if (!args(3) || std::any_of(values.begin(), values.end(), [](float value) { return value < 0 || value > 1; })) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).SetAxisWeight(v3()); break;
        case 8:
            if (!args(1) || values[0] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).SetMaxSpeed(values[0]); break;
        case 9:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).Cancel(); break;
        case 10:
            if (!args(0, 0, IntegerMode::FLAG, true)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (!ScriptProxyFor<ScriptMotionWarpProxy>(view).SetTargetPoint(related ? related->GetID() : EntityID::INVALID,
                static_cast<MotionWarpPointMode>(integer))) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        case 11:
            if (!args(1) || values[0] <= 0.0f) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptMotionWarpProxy>(view).WarpToTarget(values[0]); break;
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_IK: {
        auto* row = Row<IKSolverComponent>(target, ManagedNativeComponentKind::IK_SOLVER);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (request.index == 0) { if (!args(0)) return ManagedBridgeStatus::INVALID_ARGUMENT; output.integer = row->enabled; }
        else if (request.index == 1 || request.index == 7) {
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 1) {
                ScriptProxyFor<ScriptIKProxy>(view).SetEnabled(integer != 0);
            } else ScriptProxyFor<ScriptIKProxy>(view).SetAllEnabled(integer != 0);
        } else if (request.index == 2 || request.index == 3 || request.index == 5) {
            if (!args(0, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 2) {
                output.integer = ScriptProxyFor<ScriptIKProxy>(view).HasChain(text[0]);
            }
            if (request.index == 3) {
                output.integer = ScriptProxyFor<ScriptIKProxy>(view).IsChainEnabled(text[0]);
            }
            if (request.index == 5) {
                output.values = {ScriptProxyFor<ScriptIKProxy>(view).GetChainWeight(text[0])};
            }
        } else if (request.index == 4) {
            if (!args(0, 1, IntegerMode::FLAG) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptIKProxy>(view).SetChainEnabled(text[0], integer != 0);
        } else if (request.index == 6) {
            if (!args(1, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptIKProxy>(view).SetChainWeight(text[0], values[0]);
        } else if (request.index == 8 || request.index == 9) {
            if (!args(0, 1, IntegerMode::ZERO, true) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 8) {
                ScriptProxyFor<ScriptIKProxy>(view).SetChainTarget(text[0], related ? related->GetID() : EntityID::INVALID);
            }
            else {
                ScriptProxyFor<ScriptIKProxy>(view).SetChainPole(text[0], related ? related->GetID() : EntityID::INVALID);
            }
        } else if (request.index >= 10 && request.index <= 12) {
            const bool writeSettings = request.index == 11;
            if (!args(writeSettings ? 11 : 0, 1, writeSettings ? IntegerMode::MASK : IntegerMode::ZERO)
                || text[0].empty() || (writeSettings && integer > 7)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const float maxima[]{2, 4, 0.5f, 0.25f, 1, 1, 1, 1, 1, 1, 0.25f};
            if (writeSettings) {
                for (size_t i = 0; i < values.size(); ++i)
                    if (values[i] < 0.0f || values[i] > maxima[i]) {
                        return ManagedBridgeStatus::INVALID_ARGUMENT;
                    }
            }
            auto found = std::find_if(row->chains.begin(), row->chains.end(),
                [&](const IKChain& chain) { return chain.targetName == text[0]; });
            IKChain* chain = found != row->chains.end() && found->type == IKSolverType::FootPlace ? &*found : nullptr;
            if (request.index == 10) {
                output.integer = chain ? 1 | (chain->adjustHip ? 2 : 0) | (chain->useAnimatorIKWeight ? 4 : 0) | (chain->useRagdollFootShape ? 8 : 0) : 0;
                output.values = chain ? std::vector<float>{chain->rayUpRatio, chain->rayDownRatio,
                    chain->footSurfaceOffset, chain->correctionDeadZone, chain->maxCorrection,
                    chain->footPlantDistance, chain->smoothTime, chain->hipWeight,
                    chain->maxHipLowering, chain->maxHipRaising, chain->hipBendReserve} : std::vector<float>(11, 0.0f);
            } else if (request.index == 12) {
                output.integer = chain ? 1 | (chain->runtimeLeftGrounded ? 2 : 0) |
                    (chain->runtimeRightGrounded ? 4 : 0) | (chain->runtimeHipLimited ? 8 : 0) | (chain->runtimePhysicsFootShape ? 16 : 0) : 0;
                output.values = chain ? std::vector<float>{chain->smoothedLeft, chain->smoothedRight,
                    chain->runtimeHipTarget, chain->runtimeAppliedHip, chain->leftPlantWeight, chain->rightPlantWeight}
                    : std::vector<float>(6, 0.0f);
            } else {
                output.integer = chain != nullptr;
                if (chain) {
                    chain->rayUpRatio = values[0]; chain->rayDownRatio = values[1]; chain->footSurfaceOffset = values[2];
                    chain->correctionDeadZone = values[3]; chain->maxCorrection = values[4];
                    chain->footPlantDistance = values[5]; chain->smoothTime = values[6]; chain->hipWeight = values[7];
                    chain->maxHipLowering = values[8]; chain->maxHipRaising = values[9]; chain->hipBendReserve = values[10];
                    chain->adjustHip = (integer & 1) != 0; chain->useAnimatorIKWeight = (integer & 2) != 0;
                    chain->useRagdollFootShape = (integer & 4) != 0;
                }
            }
        } else {
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_RAGDOLL: {
        auto* row = Row<RagdollComponent>(target, ManagedNativeComponentKind::RAGDOLL);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (request.index==67) {
            const int steps=static_cast<int>(integer&127);
            if (!args(2,0,IntegerMode::MASK) || integer>255 || steps<1 || steps>64
                || values[0]<0.0f || values[1]<0.0f) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->substeps=steps; row->linearDrag=values[0]; row->angularDrag=values[1];
            row->allowRest=(integer&128)!=0;
            break;
        }
        if ((request.index >= 50 && request.index <= 66) || request.index == APPLY_RAGDOLL_DRIVE_PROFILE) {
            const auto status=RunRagdollControls(*row,target,related,request.index,integer,values,text,output);
            if(status!=ManagedBridgeStatus::OK) {
                return status;
            }
            break;
        }
        if (read) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (request.index) {
            case 0: output.integer = row->enabled; break;
            case 2: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).IsActive(); break;
            case 3: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).IsStanding(); break;
            case 4: output.values = {ScriptProxyFor<ScriptRagdollProxy>(view).GetWeight()}; break;
            case 5: output.values = {ScriptProxyFor<ScriptRagdollProxy>(view).GetDeviation()}; break;
            case 6:
                if (static_cast<int>(row->runtimeStatus) < 0 || static_cast<int>(row->runtimeStatus) > 8) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.text = {ScriptProxyFor<ScriptRagdollProxy>(view).GetStatus()}; break;
            case 7: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetParticleCount(); break;
            case 8: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetSaturatedJointCount(); break;
            case 9: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetLimitedJointCount(); break;
            case 10: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetContactCount(); break;
            case 11: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetUnmatchedBoneCount(); break;
            case 12: output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetRootCount(); break;
            default: return ManagedBridgeStatus::UNSUPPORTED;
            }
            break;
        }
        switch (request.index) {
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetEnabled(integer != 0); break;
        case 13:
            if (!args(3) || values[0] < 0 || values[1] < 0 || values[1] > 1 || values[2] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).Begin(values[0], values[1], values[2]); break;
        case 14:
            if (!args(1) || values[0] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).BeginActive(values[0]); break;
        case 15:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).End(); break;
        case 16: case 20:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 16) {
                ScriptProxyFor<ScriptRagdollProxy>(view).Push(v3());
            } else ScriptProxyFor<ScriptRagdollProxy>(view).PushAngular(v3());
            break;
        case 17: case 21:
            if (!args(7) || values[6] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 17) {
                ScriptProxyFor<ScriptRagdollProxy>(view).PushAt(v3(), v3(3), values[6]);
            } else ScriptProxyFor<ScriptRagdollProxy>(view).PushAngularAt(v3(), v3(3), values[6]);
            break;
        case 18:
            if (!args(0, 1, IntegerMode::INDEX) || text[0].find('\0') != std::string::npos) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetRoot(text[0].c_str(), static_cast<int>(integer)); break;
        case 19:
            if (!args(0, ANY_TEXT, IntegerMode::INDEX) || !Names(text)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetRoots(std::vector<std::string>(text.begin(), text.end()), static_cast<int>(integer)); break;
        case 22: case 26:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 22) {
                ScriptProxyFor<ScriptRagdollProxy>(view).SetGravity(values[0]);
            } else ScriptProxyFor<ScriptRagdollProxy>(view).SetCollapse(values[0]);
            break;
        case 23: case 25:
            if (!args(2)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 23) {
                ScriptProxyFor<ScriptRagdollProxy>(view).SetBlend(values[0], values[1]);
            } else ScriptProxyFor<ScriptRagdollProxy>(view).SetRecovery(values[0], values[1]);
            break;
        case 24:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetMuscle(values[0], values[1], values[2]); break;
        case 27:
            if (!args(2, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetStandingGuard(integer != 0, values[0], values[1]); break;
        case 28:
            if (!args(0, 0, IntegerMode::INDEX) || integer > 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetProfile(static_cast<ScriptRagdollProfile>(integer)); break;
        case 29:
            if (!args(0, ANY_TEXT) || !Names(text)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetExcludedBranches(std::vector<std::string>(text.begin(), text.end())); break;
        case 30:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetRootAnchor(values[0], values[1], values[2]); break;
        case 31:
            if (!args(0, 0, IntegerMode::MASK) || integer > 15) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetContacts((integer & 1) != 0, (integer & 2) != 0, (integer & 4) != 0, (integer & 8) != 0); break;
        case 32:
            if (!args(1, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetGroundPlane(integer != 0, values[0]); break;
        case 33:
            if (!args(0,1) || text[0].find('\0')!=std::string::npos) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->physicsAssetPath=text[0]; break;
        case 34: {
            if (!args(7,1,IntegerMode::MASK) || integer>3 || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            for (float value:values) if (value<0.0f) return ManagedBridgeStatus::INVALID_ARGUMENT;
            RagdollBodyDrive settings;
            settings.enabled=(integer&1)!=0;
            settings.space=(integer&2)!=0 ? RagdollDriveSpace::WORLD : RagdollDriveSpace::PARENT;
            settings.linearFrequency=values[0]; settings.angularFrequency=values[1];
            settings.linearDampingRatio=values[2]; settings.angularDampingRatio=values[3];
            settings.maxForce=values[4]; settings.maxTorque=values[5]; settings.targetVelocityMultiplier=values[6];
            output.integer=row->runtime.rig && row->runtime.rig->SetBodyDrive(text[0],settings);
            if (output.integer) {
                auto& overrides=row->runtime.driveOverrides;
                auto it=std::find_if(overrides.begin(),overrides.end(),[&](const auto& d){return d.bone==text[0];});
                if (it==overrides.end()) {
                    overrides.push_back({text[0],settings});
                } else it->settings=settings;
            }
            break;
        }
        case 35: {
            if (!args(0,1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer=row->runtime.rig && row->runtime.rig->ClearBodyDrive(text[0]);
            if (output.integer) {
                std::erase_if(row->runtime.driveOverrides,[&](const auto& d){return d.bone==text[0];});
            }
            break;
        }
        case 36:
            if (!args(3) || values[0]<0 || values[1]<0 || values[2]<0 || values[2]>1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->staticFriction=values[0]; row->friction=values[1]; row->restitution=values[2]; break;
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_SPRING_BONE: {
        auto* row = Row<SpringBoneComponent>(target, ManagedNativeComponentKind::SPRING_BONE);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (request.index) {
        case 0:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = row->enabled; break;
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetEnabled(integer != 0); break;
        case 2:
            if (!args(0, 1, IntegerMode::INDEX) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).EnsureChain(text[0], static_cast<int>(integer)); break;
        case 3: case 4: case 6:
            if (!args(0, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 3) {
                output.integer = ScriptProxyFor<ScriptSpringBoneProxy>(view).HasChain(text[0]);
            }
            if (request.index == 4) {
                output.integer = ScriptProxyFor<ScriptSpringBoneProxy>(view).IsChainEnabled(text[0]);
            }
            if (request.index == 6) {
                output.values = {ScriptProxyFor<ScriptSpringBoneProxy>(view).GetWeight(text[0])};
            }
            break;
        case 5:
            if (!args(0, 1, IntegerMode::FLAG) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetChainEnabled(text[0], integer != 0); break;
        case 7: case 9: case 10:
            if (!args(1, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 7) {
                ScriptProxyFor<ScriptSpringBoneProxy>(view).SetWeight(text[0], values[0]);
            }
            if (request.index == 9) {
                ScriptProxyFor<ScriptSpringBoneProxy>(view).SetLimitAngle(text[0], values[0]);
            }
            if (request.index == 10) {
                ScriptProxyFor<ScriptSpringBoneProxy>(view).SetRadius(text[0], values[0]);
            }
            break;
        case 8:
            if (!args(2, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetSpring(text[0], values[0], values[1]); break;
        case 11:
            if (!args(4, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetForce(text[0], v3(), values[3]); break;
        case 12:
            if (!args(0, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).ClearForce(text[0]); break;
        case 13:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).ResetAll(); break;
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_UI_ANIMATOR: {
        auto* row = Row<UIAnimator>(target, ManagedNativeComponentKind::UI_ANIMATOR);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (request.index == 0 || request.index == 2) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = request.index == 0 ? row->enabled : row->IsPlaying();
        } else if (request.index == 1) {
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0;
        } else if (request.index >= 3 && request.index <= 8) {
            const size_t count = request.index == 3 ? 9 : request.index <= 5 ? 5 : 3;
            if (!args(count, request.index == 8 ? 1 : 0, IntegerMode::MASK) || integer > 15 || values.back() < 0
                || (request.index == 8 && text[0].empty())) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const auto easing = static_cast<UIEasingType>(integer & 3); const bool loop = (integer & 4) != 0, pingPong = (integer & 8) != 0;
            if (request.index == 3) {
                row->PlayColor({values[0], values[1], values[2], values[3]}, {values[4], values[5], values[6], values[7]}, values[8], easing, loop, pingPong);
            }
            if (request.index == 4) {
                row->PlayPosition({values[0], values[1]}, {values[2], values[3]}, values[4], easing, loop, pingPong);
            }
            if (request.index == 5) {
                row->PlayScale({values[0], values[1]}, {values[2], values[3]}, values[4], easing, loop, pingPong);
            }
            if (request.index == 6) {
                row->PlayRotation(values[0], values[1], values[2], easing, loop, pingPong);
            }
            if (request.index == 7) {
                row->PlayFill(values[0], values[1], values[2], easing, loop, pingPong);
            }
            if (request.index == 8) {
                row->PlayMaterialFloat(text[0], values[0], values[1], values[2], easing, loop, pingPong);
            }
        } else if (request.index == 9) {
            if (!args(1) || values[0] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->SetDelay(values[0]);
        } else if (request.index == 10) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->StopAll();
        } else if (request.index == 11) {
            if (!args(0, 0, IntegerMode::INDEX) || integer > 5) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (integer) { case 0: row->StopColor(); break; case 1: row->StopPosition(); break; case 2: row->StopScale(); break;
            case 3: row->StopRotation(); break; case 4: row->StopFill(); break; case 5: row->StopMaterial(); break; }
        } else {
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_PATROL: {
        auto* row = Row<NavMeshPatrolComponent>(target, ManagedNativeComponentKind::NAV_MESH_PATROL);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (request.index) {
        case 0: case 2: case 3: case 4: case 6:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 0) {
                output.integer = row->enabled;
            }
            if (request.index == 2) {
                output.integer = ScriptProxyFor<ScriptPatrolProxy>(view).GetCurrentIndex();
            }
            if (request.index == 3) {
                output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptPatrolProxy>(view).GetWaypointCount());
            }
            if (request.index == 4) {
                const int mode = static_cast<int>(row->mode); if (mode < 0 || mode > 1) return ManagedBridgeStatus::INVALID_ARGUMENT;
                output.integer = mode;
            }
            if (request.index == 6) {
                output.values = {row->waitTime};
            }
            break;
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).SetEnabled(integer != 0); break;
        case 5:
            if (!args(0, 0, IntegerMode::INDEX) || integer > 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).SetMode(static_cast<ScriptPatrolMode>(integer)); break;
        case 7:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).SetWaitTime(values[0]); break;
        case 8:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).ClearWaypoints(); break;
        case 9:
            if (!args(5)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).AddWaypoint(v3(), values[3], values[4]); break;
        case 10:
            if (!args(3, 0, IntegerMode::INDEX)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptPatrolProxy>(view).SetWaypoint(static_cast<size_t>(integer), v3()); break;
        case 11:
            if (!args(0, 0, IntegerMode::INDEX)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).Restart(static_cast<size_t>(integer)); break;
        case 12: {
            if (!args(0, 0, IntegerMode::INDEX)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            math::Vector3 point; output.integer = ScriptProxyFor<ScriptPatrolProxy>(view).GetWaypoint(static_cast<size_t>(integer), point);
            if (output.integer) output.values = {point.x, point.y, point.z}; break;
        }
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_SPLINE_FOLLOWER: {
        auto* row = Row<SplineFollowerComponent>(target, ManagedNativeComponentKind::SPLINE_FOLLOWER);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (request.index == 0 || request.index == 2 || request.index == 3 || request.index == 5 || request.index == 9
            || request.index == 11 || request.index == 13 || request.index == 15) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 0) {
                output.integer = row->enabled;
            }
            if (request.index == 2) {
                output.integer = row->playing;
            }
            if (request.index == 3) {
                output.values = {row->speed};
            }
            if (request.index == 5) {
                output.values = {row->normalizedPosition};
            }
            if (request.index == 9) {
                const int mode = static_cast<int>(row->wrapMode); if (mode < 0 || mode > 2) return ManagedBridgeStatus::INVALID_ARGUMENT;
                output.integer = mode;
            }
            if (request.index == 11) {
                output.integer = row->orientToPath;
            }
            if (request.index == 13) {
                output.integer = row->reverse;
            }
            if (request.index == 15) {
                output.object = row->spline.Resolve(scene);
            }
        } else if (request.index == 1 || request.index == 7 || request.index == 12 || request.index == 14) {
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 1) {
                row->enabled = integer != 0;
            }
            if (request.index == 7) {
                output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).PlaySpline(integer != 0);
            }
            if (request.index == 12) {
                row->orientToPath = integer != 0;
            }
            if (request.index == 14) {
                row->reverse = integer != 0;
            }
        } else if (request.index == 4 || request.index == 6) {
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 4) {
                row->speed = values[0];
            } else output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).SetSplinePosition(values[0]);
        } else if (request.index == 8) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).PauseSpline();
        } else if (request.index == 10) {
            if (!args(0, 0, IntegerMode::INDEX) || integer > 2) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->wrapMode = static_cast<SplineWrapMode>(integer);
        } else if (request.index == 16) {
            if (!args(0, 0, IntegerMode::ZERO, true) || (related && !related->GetComponent<SplineComponent>())) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->spline.id = related ? related->GetID() : EntityID::INVALID;
        } else {
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_CAMERA_SHAKE: {
        auto* row = Row<CameraShakeComponent>(target, ManagedNativeComponentKind::CAMERA_SHAKE);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (request.index) {
        case 0: case 2: case 3: case 7: case 8:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 0) {
                output.integer = row->enabled;
            }
            if (request.index == 2) {
                output.integer = row->playing;
            }
            if (request.index == 3) {
                output.values = {row->elapsed};
            }
            if (request.index == 7) {
                output.values = {row->amplitude, row->rotationAmplitudeDegrees, row->frequency, row->duration, row->falloffPower};
            }
            if (request.index == 8) {
                output.integer = row->seed;
            }
            break;
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0; break;
        case 4:
            if (!args(2, 0, IntegerMode::SIGNED)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).StartCameraShake(values[0], values[1], static_cast<int>(integer)); break;
        case 5:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->playing = false; break;
        case 6:
            if (!args(3) || values[0] < 0 || values[1] < 0 || values[2] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->rotationAmplitudeDegrees = values[0]; row->frequency = values[1]; row->falloffPower = values[2]; break;
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA: {
        auto* row = Row<VirtualCameraComponent>(target, ManagedNativeComponentKind::VIRTUAL_CAMERA);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (request.index) {
        case 0: case 2: case 3: case 5: case 7:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 0) {
                output.integer = row->enabled;
            }
            if (request.index == 2) {
                output.integer = row->active;
            }
            if (request.index == 3) {
                output.integer = row->priority;
            }
            if (request.index == 5) {
                output.values = {row->fovY};
            }
            if (request.index == 7) {
                output.values = {row->blendInTime};
            }
            break;
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0; break;
        case 4:
            if (!args(0, 0, IntegerMode::SIGNED)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).SetVirtualCameraPriority(static_cast<int>(integer)); break;
        case 6: case 8:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 6) {
                row->fovY = std::clamp(values[0], 1.0f, 179.0f);
            } else row->blendInTime = (std::max)(0.0f, values[0]);
            break;
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_AUDIO_MIXER_SEND: {
        auto* row = Row<AudioMixerSendComponent>(target, ManagedNativeComponentKind::AUDIO_MIXER_SEND);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (request.index) {
        case 0: case 2: case 3:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (request.index == 0) {
                output.integer = row->enabled;
            }
            if (request.index == 2) {
                output.text = {row->busName};
            }
            if (request.index == 3) {
                output.values = {row->sendLevel};
            }
            break;
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0; break;
        case 4:
            if (!args(1, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).SetAudioMixerSend(text[0], values[0]); break;
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    case ManagedBridgeOp::SERVICE_FLOW_FIELD: {
        auto* row = Row<FlowField>(target, ManagedNativeComponentKind::FLOW_FIELD);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (request.index == 16) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = static_cast<int64_t>(row->forces.size()); break;
        }
        if (row->forces.empty()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        auto& force = row->forces.front();
        if (read) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (request.index) {
            case 0: output.integer = force.enabled; break;
            case 2: {
                const int type = static_cast<int>(force.fieldType); if (type < 0 || type > 6) return ManagedBridgeStatus::INVALID_ARGUMENT;
                output.integer = type; break;
            }
            case 4: output.values = {force.strength}; break;
            case 6: output.values = {force.radius}; break;
            case 8: output.values = {force.direction.x, force.direction.y, force.direction.z}; break;
            case 10: output.values = {force.noiseFrequency, force.noiseSpeed}; break;
            case 12: output.integer = force.channels; break;
            default: return ManagedBridgeStatus::UNSUPPORTED;
            }
        } else switch (request.index) {
        case 1:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptFlowFieldProxy>(view).SetEnabled(integer != 0); break;
        case 3:
            if (!args(0, 0, IntegerMode::INDEX) || integer > 4) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptFlowFieldProxy>(view).SetType(static_cast<ScriptFlowFieldType>(integer)); break;
        case 5:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptFlowFieldProxy>(view).SetSpeed(values[0]); break;
        case 7:
            if (!args(2)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptFlowFieldProxy>(view).SetRadius(values[0], values[1]); break;
        case 9:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptFlowFieldProxy>(view).SetDirection(v3()); break;
        case 11:
            if (!args(2)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptFlowFieldProxy>(view).SetTurbulence(values[0], values[1]); break;
        case 13:
            if (!args(0, 0, IntegerMode::MASK)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptFlowFieldProxy>(view).SetChannels(static_cast<uint32_t>(integer)); break;
        default: return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    default: return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!std::all_of(output.values.begin(), output.values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = std::move(output); return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
