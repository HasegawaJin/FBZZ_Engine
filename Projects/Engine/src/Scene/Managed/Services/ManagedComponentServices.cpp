/// @file    ManagedComponentServices.cpp
/// @brief   公開 runtime Component の入力を検証し既存 row/proxy に接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedComponentServices.hpp"
#include "ManagedServicesBridge.hpp"
#include "ManagedServiceSelectors.hpp"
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
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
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
    case IntegerMode::ZERO:
        return value == 0;
    case IntegerMode::FLAG:
        return value == 0 || value == 1;
    case IntegerMode::SIGNED:
        return value >= INT32_MIN && value <= INT32_MAX;
    case IntegerMode::INDEX:
        return value >= 0 && value <= INT32_MAX;
    case IntegerMode::MASK:
        return value >= 0 && value <= UINT32_MAX;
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
{
    return std::all_of(names.begin(), names.end(), [](const std::string& value) {
        return !value.empty() && value.find('\0') == std::string::npos;
    });
}

/// @brief UIAnimator の selector が、Tween を開始する 6 種のどれかを返す。
bool IsUIAnimatorPlay(UIAnimatorSelector selector)
{
    switch (selector) {
    case UIAnimatorSelector::PLAY_COLOR:
    case UIAnimatorSelector::PLAY_POSITION:
    case UIAnimatorSelector::PLAY_SCALE:
    case UIAnimatorSelector::PLAY_ROTATION:
    case UIAnimatorSelector::PLAY_FILL:
    case UIAnimatorSelector::PLAY_MATERIAL_FLOAT:
        return true;
    default:
        return false;
    }
}

/// @brief Tween を開始する selector が受け取る float の個数 (開始値・終了値・時間) を返す。
size_t UIAnimatorPlayFloatCount(UIAnimatorSelector selector)
{
    switch (selector) {
    case UIAnimatorSelector::PLAY_COLOR:
        return 9;
    case UIAnimatorSelector::PLAY_POSITION:
    case UIAnimatorSelector::PLAY_SCALE:
        return 5;
    default:
        return 3;
    }
}
} // namespace
/// 各サービスの selector は契約 (ManagedServiceSelectors.inl) の名前で扱う。
/// 読み取りか・実行条件の判定は属性表から先頭で 1 回行い、サービスごとの処理は引数の中身の検証と実行だけを行う。
ManagedBridgeStatus RunComponentServices(Scene& scene, Script& view, GameObject& target, GameObject* related,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> values,
    std::span<const std::string> text, ManagedServiceResult& result, bool fixedUpdate)
{
    if (request.flags > 1 || !std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;

    // 読み取りか・実行条件 (編集中も可か、Play 中だけか、固定更新だけか) は、契約の属性表から 1 か所で引く。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info) {
        return read ? ManagedBridgeStatus::INVALID_ARGUMENT : ManagedBridgeStatus::UNSUPPORTED;
    }
    if (read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, fixedUpdate)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 引数の個数・整数の形式・関連オブジェクトの所属を一括で検査する補助ラムダ。
    const auto args = [&](size_t floats, size_t strings = 0, IntegerMode mode = IntegerMode::ZERO, bool allowRelated = false) {
        return values.size() == floats && (strings == ANY_TEXT || text.size() == strings) && Integer(integer, mode)
            && (!related || (allowRelated && related->GetScene() == &scene && scene.GetGameObject(related->GetID()) == related));
    };
    const auto v3 = [&](size_t offset = 0) { return math::Vector3{values[offset], values[offset + 1], values[offset + 2]}; };
    // 出力を用意し、op ごとの対象コンポーネントへ振り分ける。
    ManagedServiceResult output;
    switch (request.op) {
    // MotionWarp: 目標点への補正移動の開始・取消と、軸補正・最大速度・目標点の設定。
    case ManagedBridgeOp::SERVICE_MOTION_WARP: {
        const auto selector = static_cast<MotionWarpSelector>(request.index);
        auto* row = Row<MotionWarpComponent>(target, ManagedNativeComponentKind::MOTION_WARP);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (selector) {
        case MotionWarpSelector::GET_ENABLED:
        case MotionWarpSelector::GET_IS_WARPING:
        case MotionWarpSelector::GET_REMAINING_TIME:
        case MotionWarpSelector::GET_REMAINING_DISTANCE:
        case MotionWarpSelector::GET_TARGET_POINT:
        case MotionWarpSelector::GET_TARGET_POINT_MODE:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == MotionWarpSelector::GET_ENABLED) {
                output.integer = row->enabled;
            }
            if (selector == MotionWarpSelector::GET_IS_WARPING) {
                output.integer = ScriptProxyFor<ScriptMotionWarpProxy>(view).IsWarping();
            }
            if (selector == MotionWarpSelector::GET_REMAINING_TIME) {
                output.values = {ScriptProxyFor<ScriptMotionWarpProxy>(view).GetRemainingTime()};
            }
            if (selector == MotionWarpSelector::GET_REMAINING_DISTANCE) {
                output.values = {ScriptProxyFor<ScriptMotionWarpProxy>(view).GetRemainingDistance()};
            }
            if (selector == MotionWarpSelector::GET_TARGET_POINT) {
                output.object = ScriptProxyFor<ScriptMotionWarpProxy>(view).GetTargetPoint();
            }
            if (selector == MotionWarpSelector::GET_TARGET_POINT_MODE) {
                const auto mode = ScriptProxyFor<ScriptMotionWarpProxy>(view).GetTargetPointMode();
                if (mode != MotionWarpPointMode::CAPTURED && mode != MotionWarpPointMode::LIVE) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.integer = static_cast<int64_t>(mode);
            }
            break;
        case MotionWarpSelector::SET_ENABLED:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).SetEnabled(integer != 0);
            break;
        case MotionWarpSelector::WARP_TO:
            if (!args(4) || values[3] <= 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).WarpTo(v3(), values[3]);
            break;
        case MotionWarpSelector::WARP_TO_POSE: {
            if (!args(8) || values[7] <= 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const math::Quaternion rotation{values[3], values[4], values[5], values[6]};
            const float length = rotation.Length();
            if (!std::isfinite(length) || length <= math::EPSILON) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).WarpToPose(v3(), rotation, values[7]);
            break;
        }
        case MotionWarpSelector::SET_AXIS_WEIGHT:
            if (!args(3) || std::any_of(values.begin(), values.end(), [](float value) { return value < 0 || value > 1; })) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).SetAxisWeight(v3());
            break;
        case MotionWarpSelector::SET_MAX_SPEED:
            if (!args(1) || values[0] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).SetMaxSpeed(values[0]);
            break;
        case MotionWarpSelector::CANCEL:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptMotionWarpProxy>(view).Cancel();
            break;
        case MotionWarpSelector::SET_TARGET_POINT:
            if (!args(0, 0, IntegerMode::FLAG, true)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (!ScriptProxyFor<ScriptMotionWarpProxy>(view).SetTargetPoint(related ? related->GetID() : EntityID::INVALID,
                static_cast<MotionWarpPointMode>(integer))) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            break;
        case MotionWarpSelector::WARP_TO_TARGET:
            if (!args(1) || values[0] <= 0.0f) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptMotionWarpProxy>(view).WarpToTarget(values[0]);
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // IKSolver: チェーンごとの有効・重み・目標・極点と、足接地 (FootPlace) の設定と実行時の状態。
    case ManagedBridgeOp::SERVICE_IK: {
        const auto selector = static_cast<IKSolverSelector>(request.index);
        auto* row = Row<IKSolverComponent>(target, ManagedNativeComponentKind::IK_SOLVER);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (selector == IKSolverSelector::GET_ENABLED) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = row->enabled;
        } else if (selector == IKSolverSelector::SET_ENABLED || selector == IKSolverSelector::SET_ALL_ENABLED) {
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == IKSolverSelector::SET_ENABLED) {
                ScriptProxyFor<ScriptIKProxy>(view).SetEnabled(integer != 0);
            } else {
                ScriptProxyFor<ScriptIKProxy>(view).SetAllEnabled(integer != 0);
            }
        } else if (selector == IKSolverSelector::HAS_CHAIN || selector == IKSolverSelector::GET_CHAIN_ENABLED || selector == IKSolverSelector::GET_CHAIN_WEIGHT) {
            // チェーンごとの有無・有効状態・重み・目標の読み書き。
            if (!args(0, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == IKSolverSelector::HAS_CHAIN) {
                output.integer = ScriptProxyFor<ScriptIKProxy>(view).HasChain(text[0]);
            }
            if (selector == IKSolverSelector::GET_CHAIN_ENABLED) {
                output.integer = ScriptProxyFor<ScriptIKProxy>(view).IsChainEnabled(text[0]);
            }
            if (selector == IKSolverSelector::GET_CHAIN_WEIGHT) {
                output.values = {ScriptProxyFor<ScriptIKProxy>(view).GetChainWeight(text[0])};
            }
        } else if (selector == IKSolverSelector::SET_CHAIN_ENABLED) {
            if (!args(0, 1, IntegerMode::FLAG) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptIKProxy>(view).SetChainEnabled(text[0], integer != 0);
        } else if (selector == IKSolverSelector::SET_CHAIN_WEIGHT) {
            if (!args(1, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptIKProxy>(view).SetChainWeight(text[0], values[0]);
        } else if (selector == IKSolverSelector::SET_CHAIN_TARGET || selector == IKSolverSelector::SET_CHAIN_POLE) {
            if (!args(0, 1, IntegerMode::ZERO, true) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == IKSolverSelector::SET_CHAIN_TARGET) {
                ScriptProxyFor<ScriptIKProxy>(view).SetChainTarget(text[0], related ? related->GetID() : EntityID::INVALID);
            } else {
                ScriptProxyFor<ScriptIKProxy>(view).SetChainPole(text[0], related ? related->GetID() : EntityID::INVALID);
            }
        } else if (selector == IKSolverSelector::GET_FOOT_SETTINGS || selector == IKSolverSelector::SET_FOOT_SETTINGS
            || selector == IKSolverSelector::GET_FOOT_STATE) {
            // 足の接地 (FootPlace) の設定と状態の読み書き。
            const bool writeSettings = selector == IKSolverSelector::SET_FOOT_SETTINGS;
            if (!args(writeSettings ? 11 : 0, 1, writeSettings ? IntegerMode::MASK : IntegerMode::ZERO)
                || text[0].empty() || (writeSettings && integer > 7)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const float maxima[]{2, 4, 0.5f, 0.25f, 1, 1, 1, 1, 1, 1, 0.25f};
            if (writeSettings) {
                for (size_t i = 0; i < values.size(); ++i) {
                    if (values[i] < 0.0f || values[i] > maxima[i]) {
                        return ManagedBridgeStatus::INVALID_ARGUMENT;
                    }
                }
            }
            auto found = std::find_if(row->chains.begin(), row->chains.end(),
                [&](const IKChain& chain) { return chain.targetName == text[0]; });
            IKChain* chain = found != row->chains.end() && found->type == IKSolverType::FootPlace ? &*found : nullptr;
            if (selector == IKSolverSelector::GET_FOOT_SETTINGS) {
                output.integer = chain ? 1 | (chain->adjustHip ? 2 : 0) | (chain->useAnimatorIKWeight ? 4 : 0) | (chain->useRagdollFootShape ? 8 : 0) : 0;
                output.values = chain ? std::vector<float>{chain->rayUpRatio, chain->rayDownRatio,
                    chain->footSurfaceOffset, chain->correctionDeadZone, chain->maxCorrection,
                    chain->footPlantDistance, chain->smoothTime, chain->hipWeight,
                    chain->maxHipLowering, chain->maxHipRaising, chain->hipBendReserve} : std::vector<float>(11, 0.0f);
            } else if (selector == IKSolverSelector::GET_FOOT_STATE) {
                output.integer = chain ? 1 | (chain->runtimeLeftGrounded ? 2 : 0) |
                    (chain->runtimeRightGrounded ? 4 : 0) | (chain->runtimeHipLimited ? 8 : 0) | (chain->runtimePhysicsFootShape ? 16 : 0) : 0;
                output.values = chain ? std::vector<float>{chain->smoothedLeft, chain->smoothedRight,
                    chain->runtimeHipTarget, chain->runtimeAppliedHip, chain->leftPlantWeight, chain->rightPlantWeight}
                    : std::vector<float>(6, 0.0f);
            } else {
                output.integer = chain != nullptr;
                if (chain) {
                    chain->rayUpRatio = values[0];
                    chain->rayDownRatio = values[1];
                    chain->footSurfaceOffset = values[2];
                    chain->correctionDeadZone = values[3];
                    chain->maxCorrection = values[4];
                    chain->footPlantDistance = values[5];
                    chain->smoothTime = values[6];
                    chain->hipWeight = values[7];
                    chain->maxHipLowering = values[8];
                    chain->maxHipRaising = values[9];
                    chain->hipBendReserve = values[10];
                    chain->adjustHip = (integer & 1) != 0;
                    chain->useAnimatorIKWeight = (integer & 2) != 0;
                    chain->useRagdollFootShape = (integer & 4) != 0;
                }
            }
        } else {
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // Ragdoll: 有効化・開始・終了・外力・各種設定。部位ごとの操作は RunRagdollControls、骨名の転送は ManagedRagdollTransfers が担当する。
    case ManagedBridgeOp::SERVICE_RAGDOLL: {
        const auto selector = static_cast<RagdollSelector>(request.index);
        auto* row = Row<RagdollComponent>(target, ManagedNativeComponentKind::RAGDOLL);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (selector == RagdollSelector::SET_SIMULATION) {
            const int steps = static_cast<int>(integer & 127);
            if (!args(2, 0, IntegerMode::MASK) || integer > 255 || steps < 1 || steps > 64
                || values[0] < 0.0f || values[1] < 0.0f) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->substeps = steps;
            row->linearDrag = values[0];
            row->angularDrag = values[1];
            row->allowRest = (integer & 128) != 0;
            break;
        }
        // 部位ごとの操作 (目標・外力・把持・観測・ドライブ) は RunRagdollControls が担当し、担当外の selector では nullopt を返す。
        if (const auto bodyStatus = RunRagdollControls(*row, target, related, selector, integer, values, text, output)) {
            if (*bodyStatus != ManagedBridgeStatus::OK) {
                return *bodyStatus;
            }
            break;
        }
        // Ragdoll の読み取り: 状態と各種の数を結果へ詰める。
        if (read) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (selector) {
            case RagdollSelector::GET_ENABLED:
                output.integer = row->enabled;
                break;
            case RagdollSelector::GET_IS_ACTIVE:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).IsActive();
                break;
            case RagdollSelector::GET_IS_STANDING:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).IsStanding();
                break;
            case RagdollSelector::GET_WEIGHT:
                output.values = {ScriptProxyFor<ScriptRagdollProxy>(view).GetWeight()};
                break;
            case RagdollSelector::GET_DEVIATION:
                output.values = {ScriptProxyFor<ScriptRagdollProxy>(view).GetDeviation()};
                break;
            case RagdollSelector::GET_STATUS:
                if (static_cast<int>(row->runtimeStatus) < 0 || static_cast<int>(row->runtimeStatus) > 8) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.text = {ScriptProxyFor<ScriptRagdollProxy>(view).GetStatus()};
                break;
            case RagdollSelector::GET_PARTICLE_COUNT:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetParticleCount();
                break;
            case RagdollSelector::GET_SATURATED_JOINT_COUNT:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetSaturatedJointCount();
                break;
            case RagdollSelector::GET_LIMITED_JOINT_COUNT:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetLimitedJointCount();
                break;
            case RagdollSelector::GET_CONTACT_COUNT:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetContactCount();
                break;
            case RagdollSelector::GET_UNMATCHED_BONE_COUNT:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetUnmatchedBoneCount();
                break;
            case RagdollSelector::GET_ROOT_COUNT:
                output.integer = ScriptProxyFor<ScriptRagdollProxy>(view).GetRootCount();
                break;
            default:
                return ManagedBridgeStatus::UNSUPPORTED;
            }
            break;
        }
        // Ragdoll の書き込み: 有効化・開始・終了・外力・各種設定。
        switch (selector) {
        case RagdollSelector::SET_ENABLED:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetEnabled(integer != 0);
            break;
        case RagdollSelector::BEGIN:
            if (!args(3) || values[0] < 0 || values[1] < 0 || values[1] > 1 || values[2] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).Begin(values[0], values[1], values[2]);
            break;
        case RagdollSelector::BEGIN_ACTIVE:
            if (!args(1) || values[0] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).BeginActive(values[0]);
            break;
        case RagdollSelector::END:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).End();
            break;
        // 外力と衝撃を与える。
        case RagdollSelector::PUSH:
        case RagdollSelector::PUSH_ANGULAR:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == RagdollSelector::PUSH) {
                ScriptProxyFor<ScriptRagdollProxy>(view).Push(v3());
            } else {
                ScriptProxyFor<ScriptRagdollProxy>(view).PushAngular(v3());
            }
            break;
        case RagdollSelector::PUSH_AT:
        case RagdollSelector::PUSH_ANGULAR_AT:
            if (!args(7) || values[6] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == RagdollSelector::PUSH_AT) {
                ScriptProxyFor<ScriptRagdollProxy>(view).PushAt(v3(), v3(3), values[6]);
            } else {
                ScriptProxyFor<ScriptRagdollProxy>(view).PushAngularAt(v3(), v3(3), values[6]);
            }
            break;
        // 根の骨と、重力・崩壊・ブレンド・回復・筋力の設定。
        case RagdollSelector::SET_ROOT:
            if (!args(0, 1, IntegerMode::INDEX) || text[0].find('\0') != std::string::npos) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetRoot(text[0].c_str(), static_cast<int>(integer));
            break;
        case RagdollSelector::SET_ROOTS:
            if (!args(0, ANY_TEXT, IntegerMode::INDEX) || !Names(text)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetRoots(std::vector<std::string>(text.begin(), text.end()), static_cast<int>(integer));
            break;
        case RagdollSelector::SET_GRAVITY:
        case RagdollSelector::SET_COLLAPSE:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == RagdollSelector::SET_GRAVITY) {
                ScriptProxyFor<ScriptRagdollProxy>(view).SetGravity(values[0]);
            } else {
                ScriptProxyFor<ScriptRagdollProxy>(view).SetCollapse(values[0]);
            }
            break;
        case RagdollSelector::SET_BLEND:
        case RagdollSelector::SET_RECOVERY:
            if (!args(2)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == RagdollSelector::SET_BLEND) {
                ScriptProxyFor<ScriptRagdollProxy>(view).SetBlend(values[0], values[1]);
            } else {
                ScriptProxyFor<ScriptRagdollProxy>(view).SetRecovery(values[0], values[1]);
            }
            break;
        case RagdollSelector::SET_MUSCLE:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetMuscle(values[0], values[1], values[2]);
            break;
        case RagdollSelector::SET_STANDING_GUARD:
            if (!args(2, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetStandingGuard(integer != 0, values[0], values[1]);
            break;
        // プロファイル・除外ブランチ・根の固定・接触・地面・物理アセットの設定。
        case RagdollSelector::SET_PROFILE:
            if (!args(0, 0, IntegerMode::INDEX) || integer > 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetProfile(static_cast<ScriptRagdollProfile>(integer));
            break;
        case RagdollSelector::SET_EXCLUDED_BRANCHES:
            if (!args(0, ANY_TEXT) || !Names(text)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetExcludedBranches(std::vector<std::string>(text.begin(), text.end()));
            break;
        case RagdollSelector::SET_ROOT_ANCHOR:
            if (!args(3)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetRootAnchor(values[0], values[1], values[2]);
            break;
        case RagdollSelector::SET_CONTACTS:
            if (!args(0, 0, IntegerMode::MASK) || integer > 15) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetContacts((integer & 1) != 0, (integer & 2) != 0, (integer & 4) != 0, (integer & 8) != 0);
            break;
        case RagdollSelector::SET_GROUND_PLANE:
            if (!args(1, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptRagdollProxy>(view).SetGroundPlane(integer != 0, values[0]);
            break;
        case RagdollSelector::SET_PHYSICS_ASSET:
            if (!args(0,1) || text[0].find('\0')!=std::string::npos) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->physicsAssetPath=text[0];
            break;
        // ボディごとの駆動の設定と解除。
        case RagdollSelector::SET_BODY_DRIVE: {
            if (!args(7,1,IntegerMode::MASK) || integer>3 || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            for (const float value : values) {
                if (value < 0.0f) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
            }
            RagdollBodyDrive settings;
            settings.enabled = (integer & 1) != 0;
            settings.space = (integer & 2) != 0 ? RagdollDriveSpace::WORLD : RagdollDriveSpace::PARENT;
            settings.linearFrequency = values[0];
            settings.angularFrequency = values[1];
            settings.linearDampingRatio = values[2];
            settings.angularDampingRatio = values[3];
            settings.maxForce = values[4];
            settings.maxTorque = values[5];
            settings.targetVelocityMultiplier = values[6];
            output.integer = row->runtime.rig && row->runtime.rig->SetBodyDrive(text[0], settings);
            if (output.integer) {
                auto& overrides = row->runtime.driveOverrides;
                auto it = std::find_if(overrides.begin(), overrides.end(), [&](const auto& drive) { return drive.bone == text[0]; });
                if (it == overrides.end()) {
                    overrides.push_back({text[0], settings});
                } else {
                    it->settings = settings;
                }
            }
            break;
        }
        case RagdollSelector::CLEAR_BODY_DRIVE: {
            if (!args(0,1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer=row->runtime.rig && row->runtime.rig->ClearBodyDrive(text[0]);
            if (output.integer) {
                std::erase_if(row->runtime.driveOverrides, [&](const auto& d) { return d.bone == text[0]; });
            }
            break;
        }
        // 表面の摩擦と反発の設定。
        case RagdollSelector::SET_SURFACE:
            if (!args(3) || values[0]<0 || values[1]<0 || values[2]<0 || values[2]>1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->staticFriction=values[0];
            row->friction=values[1];
            row->restitution=values[2];
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // SpringBone: チェーンの生成・有効・重み・ばね・制限・外力。
    case ManagedBridgeOp::SERVICE_SPRING_BONE: {
        const auto selector = static_cast<SpringBoneSelector>(request.index);
        auto* row = Row<SpringBoneComponent>(target, ManagedNativeComponentKind::SPRING_BONE);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (selector) {
        // 有効状態の読み書き。
        case SpringBoneSelector::GET_ENABLED:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = row->enabled;
            break;
        case SpringBoneSelector::SET_ENABLED:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetEnabled(integer != 0);
            break;
        // チェーンの生成と、チェーンごとの有効状態・重みの読み書き。
        case SpringBoneSelector::ENSURE_CHAIN:
            if (!args(0, 1, IntegerMode::INDEX) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).EnsureChain(text[0], static_cast<int>(integer));
            break;
        case SpringBoneSelector::HAS_CHAIN:
        case SpringBoneSelector::GET_CHAIN_ENABLED:
        case SpringBoneSelector::GET_WEIGHT:
            if (!args(0, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SpringBoneSelector::HAS_CHAIN) {
                output.integer = ScriptProxyFor<ScriptSpringBoneProxy>(view).HasChain(text[0]);
            }
            if (selector == SpringBoneSelector::GET_CHAIN_ENABLED) {
                output.integer = ScriptProxyFor<ScriptSpringBoneProxy>(view).IsChainEnabled(text[0]);
            }
            if (selector == SpringBoneSelector::GET_WEIGHT) {
                output.values = {ScriptProxyFor<ScriptSpringBoneProxy>(view).GetWeight(text[0])};
            }
            break;
        case SpringBoneSelector::SET_CHAIN_ENABLED:
            if (!args(0, 1, IntegerMode::FLAG) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetChainEnabled(text[0], integer != 0);
            break;
        case SpringBoneSelector::SET_WEIGHT:
        case SpringBoneSelector::SET_LIMIT_ANGLE:
        // 半径・ばね・外力・全リセットの設定。
        case SpringBoneSelector::SET_RADIUS:
            if (!args(1, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SpringBoneSelector::SET_WEIGHT) {
                ScriptProxyFor<ScriptSpringBoneProxy>(view).SetWeight(text[0], values[0]);
            }
            if (selector == SpringBoneSelector::SET_LIMIT_ANGLE) {
                ScriptProxyFor<ScriptSpringBoneProxy>(view).SetLimitAngle(text[0], values[0]);
            }
            if (selector == SpringBoneSelector::SET_RADIUS) {
                ScriptProxyFor<ScriptSpringBoneProxy>(view).SetRadius(text[0], values[0]);
            }
            break;
        case SpringBoneSelector::SET_SPRING:
            if (!args(2, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetSpring(text[0], values[0], values[1]);
            break;
        case SpringBoneSelector::SET_FORCE:
            if (!args(4, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).SetForce(text[0], v3(), values[3]);
            break;
        case SpringBoneSelector::CLEAR_FORCE:
            if (!args(0, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).ClearForce(text[0]);
            break;
        case SpringBoneSelector::RESET_ALL:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptSpringBoneProxy>(view).ResetAll();
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // UIAnimator: UI の Tween (色・位置・拡縮・回転・塗り・材質) の開始と停止。
    case ManagedBridgeOp::SERVICE_UI_ANIMATOR: {
        const auto selector = static_cast<UIAnimatorSelector>(request.index);
        auto* row = Row<UIAnimator>(target, ManagedNativeComponentKind::UI_ANIMATOR);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        // 読み取り: 有効状態と再生中かどうか。
        if (selector == UIAnimatorSelector::GET_ENABLED || selector == UIAnimatorSelector::GET_IS_PLAYING) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = selector == UIAnimatorSelector::GET_ENABLED ? row->enabled : row->IsPlaying();
        } else if (selector == UIAnimatorSelector::SET_ENABLED) {
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0;
        } else if (IsUIAnimatorPlay(selector)) {
            // Tween の再生。チャンネルごとに、イージング・ループ・往復の指定を取り出して開始する。
            const size_t count = UIAnimatorPlayFloatCount(selector);
            if (!args(count, selector == UIAnimatorSelector::PLAY_MATERIAL_FLOAT ? 1 : 0, IntegerMode::MASK) || integer > 15 || values.back() < 0
                || (selector == UIAnimatorSelector::PLAY_MATERIAL_FLOAT && text[0].empty())) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            const auto easing = static_cast<UIEasingType>(integer & 3);
            const bool loop = (integer & 4) != 0;
            const bool pingPong = (integer & 8) != 0;
            if (selector == UIAnimatorSelector::PLAY_COLOR) {
                row->PlayColor({values[0], values[1], values[2], values[3]}, {values[4], values[5], values[6], values[7]}, values[8], easing, loop, pingPong);
            }
            if (selector == UIAnimatorSelector::PLAY_POSITION) {
                row->PlayPosition({values[0], values[1]}, {values[2], values[3]}, values[4], easing, loop, pingPong);
            }
            if (selector == UIAnimatorSelector::PLAY_SCALE) {
                row->PlayScale({values[0], values[1]}, {values[2], values[3]}, values[4], easing, loop, pingPong);
            }
            if (selector == UIAnimatorSelector::PLAY_ROTATION) {
                row->PlayRotation(values[0], values[1], values[2], easing, loop, pingPong);
            }
            if (selector == UIAnimatorSelector::PLAY_FILL) {
                row->PlayFill(values[0], values[1], values[2], easing, loop, pingPong);
            }
            if (selector == UIAnimatorSelector::PLAY_MATERIAL_FLOAT) {
                row->PlayMaterialFloat(text[0], values[0], values[1], values[2], easing, loop, pingPong);
            }
        } else if (selector == UIAnimatorSelector::SET_DELAY) {
            // 開始までの遅延の設定。
            if (!args(1) || values[0] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->SetDelay(values[0]);
        } else if (selector == UIAnimatorSelector::STOP_ALL) {
            // 全 Tween の停止。
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->StopAll();
        } else if (selector == UIAnimatorSelector::STOP_CHANNEL) {
            if (!args(0, 0, IntegerMode::INDEX) || integer > 5) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            // integer は C# の UITweenChannel (COLOR, POSITION, SCALE, ROTATION, FILL, MATERIAL の順に 0 から 5)。
            switch (integer) {
            case 0:
                row->StopColor();
                break;
            case 1:
                row->StopPosition();
                break;
            case 2:
                row->StopScale();
                break;
            case 3:
                row->StopRotation();
                break;
            case 4:
                row->StopFill();
                break;
            case 5:
                row->StopMaterial();
                break;
            }
        } else {
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // NavMeshPatrol: 巡回の有効・モード・待ち時間・経由点の編集。
    case ManagedBridgeOp::SERVICE_PATROL: {
        const auto selector = static_cast<NavMeshPatrolSelector>(request.index);
        auto* row = Row<NavMeshPatrolComponent>(target, ManagedNativeComponentKind::NAV_MESH_PATROL);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (selector) {
        // 巡回の状態の読み取り。
        case NavMeshPatrolSelector::GET_ENABLED:
        case NavMeshPatrolSelector::GET_CURRENT_INDEX:
        case NavMeshPatrolSelector::GET_WAYPOINT_COUNT:
        case NavMeshPatrolSelector::GET_MODE:
        case NavMeshPatrolSelector::GET_WAIT_TIME:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == NavMeshPatrolSelector::GET_ENABLED) {
                output.integer = row->enabled;
            }
            if (selector == NavMeshPatrolSelector::GET_CURRENT_INDEX) {
                output.integer = ScriptProxyFor<ScriptPatrolProxy>(view).GetCurrentIndex();
            }
            if (selector == NavMeshPatrolSelector::GET_WAYPOINT_COUNT) {
                output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptPatrolProxy>(view).GetWaypointCount());
            }
            if (selector == NavMeshPatrolSelector::GET_MODE) {
                const int mode = static_cast<int>(row->mode);
                if (mode < 0 || mode > 1) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.integer = mode;
            }
            if (selector == NavMeshPatrolSelector::GET_WAIT_TIME) {
                output.values = {row->waitTime};
            }
            break;
        // 巡回の設定の書き込み。
        case NavMeshPatrolSelector::SET_ENABLED:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).SetEnabled(integer != 0);
            break;
        case NavMeshPatrolSelector::SET_MODE:
            if (!args(0, 0, IntegerMode::INDEX) || integer > 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).SetMode(static_cast<ScriptPatrolMode>(integer));
            break;
        case NavMeshPatrolSelector::SET_WAIT_TIME:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).SetWaitTime(values[0]);
            break;
        case NavMeshPatrolSelector::CLEAR_WAYPOINTS:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).ClearWaypoints();
            break;
        // 経由点の追加・更新と、巡回の再開。
        case NavMeshPatrolSelector::ADD_WAYPOINT:
            if (!args(5)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).AddWaypoint(v3(), values[3], values[4]);
            break;
        case NavMeshPatrolSelector::SET_WAYPOINT:
            if (!args(3, 0, IntegerMode::INDEX)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptPatrolProxy>(view).SetWaypoint(static_cast<size_t>(integer), v3());
            break;
        case NavMeshPatrolSelector::RESTART:
            if (!args(0, 0, IntegerMode::INDEX)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            ScriptProxyFor<ScriptPatrolProxy>(view).Restart(static_cast<size_t>(integer));
            break;
        // 経由点の読み取り。
        case NavMeshPatrolSelector::GET_WAYPOINT: {
            if (!args(0, 0, IntegerMode::INDEX)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            math::Vector3 point;
            output.integer = ScriptProxyFor<ScriptPatrolProxy>(view).GetWaypoint(static_cast<size_t>(integer), point);
            if (output.integer) {
                output.values = {point.x, point.y, point.z};
            }
            break;
        }
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // SplineFollower: スプライン追従の再生・一時停止・速度・位置・巻き戻し・対象スプラインの設定。
    case ManagedBridgeOp::SERVICE_SPLINE_FOLLOWER: {
        const auto selector = static_cast<SplineFollowerSelector>(request.index);
        auto* row = Row<SplineFollowerComponent>(target, ManagedNativeComponentKind::SPLINE_FOLLOWER);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        // 読み取り: 有効状態・再生・速度・位置・巻き戻し・向き・逆走・対象のスプライン。
        if (selector == SplineFollowerSelector::GET_ENABLED || selector == SplineFollowerSelector::GET_IS_PLAYING || selector == SplineFollowerSelector::GET_SPEED || selector == SplineFollowerSelector::GET_NORMALIZED_POSITION || selector == SplineFollowerSelector::GET_WRAP_MODE
            || selector == SplineFollowerSelector::GET_ORIENT_TO_PATH || selector == SplineFollowerSelector::GET_REVERSE || selector == SplineFollowerSelector::GET_SPLINE_OBJECT) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SplineFollowerSelector::GET_ENABLED) {
                output.integer = row->enabled;
            }
            if (selector == SplineFollowerSelector::GET_IS_PLAYING) {
                output.integer = row->playing;
            }
            if (selector == SplineFollowerSelector::GET_SPEED) {
                output.values = {row->speed};
            }
            if (selector == SplineFollowerSelector::GET_NORMALIZED_POSITION) {
                output.values = {row->normalizedPosition};
            }
            if (selector == SplineFollowerSelector::GET_WRAP_MODE) {
                const int mode = static_cast<int>(row->wrapMode);
                if (mode < 0 || mode > 2) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.integer = mode;
            }
            if (selector == SplineFollowerSelector::GET_ORIENT_TO_PATH) {
                output.integer = row->orientToPath;
            }
            if (selector == SplineFollowerSelector::GET_REVERSE) {
                output.integer = row->reverse;
            }
            if (selector == SplineFollowerSelector::GET_SPLINE_OBJECT) {
                output.object = row->spline.Resolve(scene);
            }
        } else if (selector == SplineFollowerSelector::SET_ENABLED || selector == SplineFollowerSelector::PLAY || selector == SplineFollowerSelector::SET_ORIENT_TO_PATH || selector == SplineFollowerSelector::SET_REVERSE) {
            // 有効化・再生・向き・逆走の切り替え。
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SplineFollowerSelector::SET_ENABLED) {
                row->enabled = integer != 0;
            }
            if (selector == SplineFollowerSelector::PLAY) {
                output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).PlaySpline(integer != 0);
            }
            if (selector == SplineFollowerSelector::SET_ORIENT_TO_PATH) {
                row->orientToPath = integer != 0;
            }
            if (selector == SplineFollowerSelector::SET_REVERSE) {
                row->reverse = integer != 0;
            }
        } else if (selector == SplineFollowerSelector::SET_SPEED || selector == SplineFollowerSelector::SET_NORMALIZED_POSITION) {
            // 速度の設定。
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == SplineFollowerSelector::SET_SPEED) {
                row->speed = values[0];
            } else {
                output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).SetSplinePosition(values[0]);
            }
        } else if (selector == SplineFollowerSelector::PAUSE) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).PauseSpline();
        } else if (selector == SplineFollowerSelector::SET_WRAP_MODE) {
            // 巻き戻しの動作 (WrapMode) の設定。
            if (!args(0, 0, IntegerMode::INDEX) || integer > 2) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->wrapMode = static_cast<SplineWrapMode>(integer);
        } else if (selector == SplineFollowerSelector::BIND_SPLINE) {
            // 追従するスプラインのオブジェクトの設定。
            if (!args(0, 0, IntegerMode::ZERO, true) || (related && !related->GetComponent<SplineComponent>())) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->spline.id = related ? related->GetID() : EntityID::INVALID;
        } else {
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // CameraShake: カメラ揺れの再生・停止・設定。
    case ManagedBridgeOp::SERVICE_CAMERA_SHAKE: {
        const auto selector = static_cast<CameraShakeSelector>(request.index);
        auto* row = Row<CameraShakeComponent>(target, ManagedNativeComponentKind::CAMERA_SHAKE);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (selector) {
        // 読み取り: 有効状態・再生中・経過時間・設定・シード。
        case CameraShakeSelector::GET_ENABLED:
        case CameraShakeSelector::GET_IS_PLAYING:
        case CameraShakeSelector::GET_ELAPSED:
        case CameraShakeSelector::GET_SETTINGS:
        case CameraShakeSelector::GET_SEED:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == CameraShakeSelector::GET_ENABLED) {
                output.integer = row->enabled;
            }
            if (selector == CameraShakeSelector::GET_IS_PLAYING) {
                output.integer = row->playing;
            }
            if (selector == CameraShakeSelector::GET_ELAPSED) {
                output.values = {row->elapsed};
            }
            if (selector == CameraShakeSelector::GET_SETTINGS) {
                output.values = {row->amplitude, row->rotationAmplitudeDegrees, row->frequency, row->duration, row->falloffPower};
            }
            if (selector == CameraShakeSelector::GET_SEED) {
                output.integer = row->seed;
            }
            break;
        // 書き込み: 有効化・再生・停止・設定。
        case CameraShakeSelector::SET_ENABLED:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0;
            break;
        case CameraShakeSelector::PLAY:
            if (!args(2, 0, IntegerMode::SIGNED)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).StartCameraShake(values[0], values[1], static_cast<int>(integer));
            break;
        case CameraShakeSelector::STOP:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->playing = false;
            break;
        case CameraShakeSelector::CONFIGURE:
            if (!args(3) || values[0] < 0 || values[1] < 0 || values[2] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->rotationAmplitudeDegrees = values[0];
            row->frequency = values[1];
            row->falloffPower = values[2];
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // VirtualCamera: 優先度・視野角・ブレンド時間の読み書き。
    case ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA: {
        const auto selector = static_cast<VirtualCameraSelector>(request.index);
        auto* row = Row<VirtualCameraComponent>(target, ManagedNativeComponentKind::VIRTUAL_CAMERA);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (selector) {
        // 読み取り: 有効状態・アクティブか・優先度・視野角。
        case VirtualCameraSelector::GET_ENABLED:
        case VirtualCameraSelector::GET_IS_ACTIVE:
        case VirtualCameraSelector::GET_PRIORITY:
        case VirtualCameraSelector::GET_FIELD_OF_VIEW:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == VirtualCameraSelector::GET_ENABLED) {
                output.integer = row->enabled;
            }
            if (selector == VirtualCameraSelector::GET_IS_ACTIVE) {
                output.integer = row->active;
            }
            if (selector == VirtualCameraSelector::GET_PRIORITY) {
                output.integer = row->priority;
            }
            if (selector == VirtualCameraSelector::GET_FIELD_OF_VIEW) {
                output.values = {row->fovY};
            }
            break;
        // 書き込み: 有効化・優先度・視野角。
        case VirtualCameraSelector::SET_ENABLED:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0;
            break;
        case VirtualCameraSelector::SET_PRIORITY:
            if (!args(0, 0, IntegerMode::SIGNED)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).SetVirtualCameraPriority(static_cast<int>(integer));
            break;
        case VirtualCameraSelector::SET_FIELD_OF_VIEW:
            if (!args(1)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->fovY = std::clamp(values[0], 1.0f, 179.0f);
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // AudioMixerSend: 送り先バスと送り量の読み書き。
    case ManagedBridgeOp::SERVICE_AUDIO_MIXER_SEND: {
        const auto selector = static_cast<AudioMixerSendSelector>(request.index);
        auto* row = Row<AudioMixerSendComponent>(target, ManagedNativeComponentKind::AUDIO_MIXER_SEND);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        switch (selector) {
        // 読み取り: 有効状態・送り先のバス・送り量。
        case AudioMixerSendSelector::GET_ENABLED:
        case AudioMixerSendSelector::GET_BUS:
        case AudioMixerSendSelector::GET_LEVEL:
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            if (selector == AudioMixerSendSelector::GET_ENABLED) {
                output.integer = row->enabled;
            }
            if (selector == AudioMixerSendSelector::GET_BUS) {
                output.text = {row->busName};
            }
            if (selector == AudioMixerSendSelector::GET_LEVEL) {
                output.values = {row->sendLevel};
            }
            break;
        // 書き込み: 有効化と送り先・送り量。
        case AudioMixerSendSelector::SET_ENABLED:
            if (!args(0, 0, IntegerMode::FLAG)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            row->enabled = integer != 0;
            break;
        case AudioMixerSendSelector::SET_SEND:
            if (!args(1, 1) || text[0].empty()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = ScriptProxyFor<ScriptGameplayProxy>(view).SetAudioMixerSend(text[0], values[0]);
            break;
        default:
            return ManagedBridgeStatus::UNSUPPORTED;
        }
        break;
    }
    // FlowField: 先頭の力場の種類・強さ・範囲・方向・乱流・チャンネルの読み書き。
    case ManagedBridgeOp::SERVICE_FLOW_FIELD: {
        const auto selector = static_cast<FlowFieldSelector>(request.index);
        auto* row = Row<FlowField>(target, ManagedNativeComponentKind::FLOW_FIELD);
        if (!row) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        // 力場の数の読み取り。
        if (selector == FlowFieldSelector::GET_FORCE_COUNT) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            output.integer = static_cast<int64_t>(row->forces.size());
            break;
        }
        if (row->forces.empty()) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        // 先頭の力場を対象に、読み取りと書き込みを行う。
        auto& force = row->forces.front();
        if (read) {
            if (!args(0)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            switch (selector) {
            // 読み取り: 有効状態・種類・強さ・範囲・方向・乱流・チャンネル。
            case FlowFieldSelector::GET_ENABLED:
                output.integer = force.enabled;
                break;
            case FlowFieldSelector::GET_TYPE: {
                const int type = static_cast<int>(force.fieldType);
                if (type < 0 || type > 6) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                output.integer = type;
                break;
            }
            case FlowFieldSelector::GET_SPEED:
                output.values = {force.strength};
                break;
            case FlowFieldSelector::GET_RADIUS:
                output.values = {force.radius};
                break;
            case FlowFieldSelector::GET_DIRECTION:
                output.values = {force.direction.x, force.direction.y, force.direction.z};
                break;
            case FlowFieldSelector::GET_TURBULENCE:
                output.values = {force.noiseFrequency, force.noiseSpeed};
                break;
            case FlowFieldSelector::GET_CHANNELS:
                output.integer = force.channels;
                break;
            default:
                return ManagedBridgeStatus::UNSUPPORTED;
            }
        } else switch (selector) {
            // 書き込み: 各項目を検査してから反映する。
            case FlowFieldSelector::SET_ENABLED:
                if (!args(0, 0, IntegerMode::FLAG)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                ScriptProxyFor<ScriptFlowFieldProxy>(view).SetEnabled(integer != 0);
                break;
            case FlowFieldSelector::SET_TYPE:
                if (!args(0, 0, IntegerMode::INDEX) || integer > 4) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                ScriptProxyFor<ScriptFlowFieldProxy>(view).SetType(static_cast<ScriptFlowFieldType>(integer));
                break;
            case FlowFieldSelector::SET_SPEED:
                if (!args(1)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                ScriptProxyFor<ScriptFlowFieldProxy>(view).SetSpeed(values[0]);
                break;
            case FlowFieldSelector::SET_RADIUS:
                if (!args(2)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                ScriptProxyFor<ScriptFlowFieldProxy>(view).SetRadius(values[0], values[1]);
                break;
            case FlowFieldSelector::SET_DIRECTION:
                if (!args(3)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                ScriptProxyFor<ScriptFlowFieldProxy>(view).SetDirection(v3());
                break;
            case FlowFieldSelector::SET_TURBULENCE:
                if (!args(2)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                ScriptProxyFor<ScriptFlowFieldProxy>(view).SetTurbulence(values[0], values[1]);
                break;
            case FlowFieldSelector::SET_CHANNELS:
                if (!args(0, 0, IntegerMode::MASK)) {
                    return ManagedBridgeStatus::INVALID_ARGUMENT;
                }
                ScriptProxyFor<ScriptFlowFieldProxy>(view).SetChannels(static_cast<uint32_t>(integer));
                break;
            default:
                return ManagedBridgeStatus::UNSUPPORTED;
            }
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!std::all_of(output.values.begin(), output.values.end(), [](float value) { return std::isfinite(value); })) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
