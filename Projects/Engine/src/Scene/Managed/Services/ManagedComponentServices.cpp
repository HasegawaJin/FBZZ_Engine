/// @file    ManagedComponentServices.cpp
/// @brief   公開 runtime Component の入力を検証し既存 row/proxy に接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedComponentServices.hpp"
#include "ManagedServiceCall.hpp"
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
#include <type_traits>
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
bool AllFinite(std::span<const float> values)
{
    return std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); });
}
bool NoneNegative(std::span<const float> values)
{
    return std::none_of(values.begin(), values.end(), [](float value) { return value < 0.0f; });
}

/// @brief 1 回のコンポーネントサービス呼び出しの入力と出力。
/// 各サービスは「引数の検査 → 処理 → 出力の有限チェック → result への移動」を Finish で同じ順に行う。
struct ComponentCall {
    ComponentCall(const ManagedServiceCall& call, ManagedServiceResult& out)
        : scene(call.scene), view(call.view), target(call.target), related(call.related), index(call.request.index),
          integer(call.integer), values(call.values), text(call.text), read(call.request.flags == 1), result(out)
    {
    }
    Scene& scene;                      ///< 呼び出しの対象のシーン。
    Script& view;                      ///< target へ束縛済みの Script 文脈。
    GameObject& target;                ///< 対象のオブジェクト。
    GameObject* related;               ///< 関連オブジェクト。無ければ nullptr。
    uint32_t index;                    ///< C# から届いた selector 番号。
    int64_t integer;                   ///< パケットの整数引数。
    std::span<const float> values;     ///< パケットの数値引数 (すべて有限)。
    std::span<const std::string> text; ///< パケットの文字列引数。
    bool read;                         ///< 読み取り要求なら true。
    ManagedServiceResult output;       ///< 処理中の出力。成功したときだけ result へ移す。
    ManagedServiceResult& result;      ///< 呼び出し元へ返す出力。

    /// @brief 引数の個数・整数の形式・関連オブジェクトの所属を一括で検査する。
    bool Args(size_t floats, size_t strings = 0, IntegerMode mode = IntegerMode::ZERO, bool allowRelated = false) const
    {
        return values.size() == floats && (strings == ANY_TEXT || text.size() == strings) && Integer(integer, mode)
            && (!related || (allowRelated && related->GetScene() == &scene && scene.GetGameObject(related->GetID()) == related));
    }
    /// @brief Args の検査に加え、文字列が 1 つで空でないことを確かめる。
    bool NamedArgs(size_t floats, IntegerMode mode = IntegerMode::ZERO, bool allowRelated = false) const
    {
        return Args(floats, 1, mode, allowRelated) && !text[0].empty();
    }
    math::Vector3 V3(size_t offset = 0) const { return math::Vector3{values[offset], values[offset + 1], values[offset + 2]}; }
    EntityID RelatedId() const { return related ? related->GetID() : EntityID::INVALID; }
    template<typename Proxy>
    Proxy Proxied() const { return ScriptProxyFor<Proxy>(view); }
    /// @brief 出力の値が有限か確かめて result へ移す。有限でなければ INVALID_ARGUMENT。
    ManagedBridgeStatus Complete()
    {
        if (!AllFinite(output.values)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        result = std::move(output);
        return ManagedBridgeStatus::OK;
    }
    /// @brief 引数の検証が通れば body を実行して Complete する。検証に落ちるか body が false を返せば INVALID_ARGUMENT。
    template<typename Body>
    ManagedBridgeStatus Finish(bool valid, Body&& body)
    {
        if (!valid) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if constexpr (std::is_same_v<std::invoke_result_t<Body&>, bool>) {
            if (!body()) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
        } else {
            body();
        }
        return Complete();
    }
};

/// @brief selector の row を引き、無ければ NOT_FOUND を返してから Handler を呼ぶ。
template<typename T, ManagedNativeComponentKind KIND, ManagedBridgeStatus (*Handler)(ComponentCall&, T&)>
ManagedBridgeStatus WithRow(ComponentCall& c)
{
    T* row = Row<T>(c.target, KIND);
    if (!row) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    return Handler(c, *row);
}

/// @brief MotionWarp の WarpToPose。回転が零に近いか非有限なら INVALID_ARGUMENT。
ManagedBridgeStatus WarpToPose(ComponentCall& c)
{
    if (!c.Args(8)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const math::Quaternion rotation{c.values[3], c.values[4], c.values[5], c.values[6]};
    const float length = rotation.Length();
    return c.Finish(c.values[7] > 0 && std::isfinite(length) && length > math::EPSILON, [&] {
        c.Proxied<ScriptMotionWarpProxy>().WarpToPose(c.V3(), rotation, c.values[7]);
    });
}

/// @brief MotionWarp: 目標点への補正移動の開始・取消と、軸補正・最大速度・目標点の設定。
ManagedBridgeStatus RunMotionWarpService(ComponentCall& c, MotionWarpComponent& row)
{
    const auto selector = static_cast<MotionWarpSelector>(c.index);
    auto warp = c.Proxied<ScriptMotionWarpProxy>();
    switch (selector) {
    case MotionWarpSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case MotionWarpSelector::GET_IS_WARPING:
        return c.Finish(c.Args(0), [&] { c.output.integer = warp.IsWarping(); });
    case MotionWarpSelector::GET_REMAINING_TIME:
        return c.Finish(c.Args(0), [&] { c.output.values = {warp.GetRemainingTime()}; });
    case MotionWarpSelector::GET_REMAINING_DISTANCE:
        return c.Finish(c.Args(0), [&] { c.output.values = {warp.GetRemainingDistance()}; });
    case MotionWarpSelector::GET_TARGET_POINT:
        return c.Finish(c.Args(0), [&] { c.output.object = warp.GetTargetPoint(); });
    case MotionWarpSelector::GET_TARGET_POINT_MODE: {
        const auto mode = warp.GetTargetPointMode();
        return c.Finish(c.Args(0) && (mode == MotionWarpPointMode::CAPTURED || mode == MotionWarpPointMode::LIVE),
            [&] { c.output.integer = static_cast<int64_t>(mode); });
    }
    case MotionWarpSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { warp.SetEnabled(c.integer != 0); });
    case MotionWarpSelector::WARP_TO:
        return c.Finish(c.Args(4) && !(c.values[3] <= 0), [&] { warp.WarpTo(c.V3(), c.values[3]); });
    case MotionWarpSelector::WARP_TO_POSE:
        return WarpToPose(c);
    case MotionWarpSelector::SET_AXIS_WEIGHT:
        return c.Finish(c.Args(3) && std::none_of(c.values.begin(), c.values.end(), [](float value) { return value < 0 || value > 1; }),
            [&] { warp.SetAxisWeight(c.V3()); });
    case MotionWarpSelector::SET_MAX_SPEED:
        return c.Finish(c.Args(1) && !(c.values[0] < 0), [&] { warp.SetMaxSpeed(c.values[0]); });
    case MotionWarpSelector::CANCEL:
        return c.Finish(c.Args(0), [&] { warp.Cancel(); });
    case MotionWarpSelector::SET_TARGET_POINT:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG, true), [&] {
            return static_cast<bool>(warp.SetTargetPoint(c.RelatedId(), static_cast<MotionWarpPointMode>(c.integer)));
        });
    case MotionWarpSelector::WARP_TO_TARGET:
        return c.Finish(c.Args(1) && !(c.values[0] <= 0.0f), [&] { c.output.integer = warp.WarpToTarget(c.values[0]); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// 足の接地 (FootPlace) の設定値の並び。GET/SET_FOOT_SETTINGS の values と同じ順で、上限は FOOT_SETTING_MAXIMA に対応する。
constexpr float IKChain::* FOOT_SETTING_FIELDS[] = {&IKChain::rayUpRatio, &IKChain::rayDownRatio, &IKChain::footSurfaceOffset,
    &IKChain::correctionDeadZone, &IKChain::maxCorrection, &IKChain::footPlantDistance, &IKChain::smoothTime,
    &IKChain::hipWeight, &IKChain::maxHipLowering, &IKChain::maxHipRaising, &IKChain::hipBendReserve};
constexpr float FOOT_SETTING_MAXIMA[]{2, 4, 0.5f, 0.25f, 1, 1, 1, 1, 1, 1, 0.25f};
/// 足の接地の実行時の状態値の並び (GET_FOOT_STATE の values)。
constexpr float IKChain::* FOOT_STATE_FIELDS[] = {&IKChain::smoothedLeft, &IKChain::smoothedRight,
    &IKChain::runtimeHipTarget, &IKChain::runtimeAppliedHip, &IKChain::leftPlantWeight, &IKChain::rightPlantWeight};

/// @brief flag が真なら bit、偽なら 0 を返す。ビット集合の組み立てに使う。
int64_t Bit(bool flag, int64_t bit)
{
    return flag ? bit : 0;
}

/// @brief 足の設定の読み書きの引数 (個数・整数・チェーン名・値の範囲) が正しいか返す。
bool FootArgsValid(const ComponentCall& c, bool write)
{
    if (!c.Args(write ? 11 : 0, 1, write ? IntegerMode::MASK : IntegerMode::ZERO) || c.text[0].empty() || (write && c.integer > 7)) {
        return false;
    }
    for (size_t i = 0; write && i < c.values.size(); ++i) {
        if (c.values[i] < 0.0f || c.values[i] > FOOT_SETTING_MAXIMA[i]) {
            return false;
        }
    }
    return true;
}

/// @brief 足の接地チェーン (無ければ nullptr) の設定のビット (1: 有効、2: 腰、4: Animator の重み、8: Ragdoll の足形状) と値を out へ詰める。
void ReadFootSettings(const IKChain* chain, ManagedServiceResult& out)
{
    out.integer = chain ? 1 | Bit(chain->adjustHip, 2) | Bit(chain->useAnimatorIKWeight, 4) | Bit(chain->useRagdollFootShape, 8) : 0;
    out.values.assign(std::size(FOOT_SETTING_FIELDS), 0.0f);
    for (size_t i = 0; chain && i < out.values.size(); ++i) {
        out.values[i] = chain->*FOOT_SETTING_FIELDS[i];
    }
}

/// @brief 足の接地チェーン (無ければ nullptr) の実行時の状態のビット (1: 有効、2: 左接地、4: 右接地、8: 腰制限、16: 物理足形状) と値を out へ詰める。
void ReadFootState(const IKChain* chain, ManagedServiceResult& out)
{
    out.integer = chain ? 1 | Bit(chain->runtimeLeftGrounded, 2) | Bit(chain->runtimeRightGrounded, 4)
        | Bit(chain->runtimeHipLimited, 8) | Bit(chain->runtimePhysicsFootShape, 16) : 0;
    out.values.assign(std::size(FOOT_STATE_FIELDS), 0.0f);
    for (size_t i = 0; chain && i < out.values.size(); ++i) {
        out.values[i] = chain->*FOOT_STATE_FIELDS[i];
    }
}

/// @brief 足の接地チェーン (無ければ nullptr) へ設定値とビットを書き込み、書けたかを出力へ入れる。
void WriteFootSettings(const ComponentCall& c, IKChain* chain, ManagedServiceResult& out)
{
    out.integer = chain != nullptr;
    if (!chain) {
        return;
    }
    for (size_t i = 0; i < c.values.size(); ++i) {
        chain->*FOOT_SETTING_FIELDS[i] = c.values[i];
    }
    chain->adjustHip = (c.integer & 1) != 0;
    chain->useAnimatorIKWeight = (c.integer & 2) != 0;
    chain->useRagdollFootShape = (c.integer & 4) != 0;
}

/// @brief IK の足の接地 (FootPlace) の設定の取得・設定と状態の取得。
ManagedBridgeStatus RunIKFootService(ComponentCall& c, IKSolverComponent& row, IKSolverSelector selector)
{
    const bool write = selector == IKSolverSelector::SET_FOOT_SETTINGS;
    if (!FootArgsValid(c, write)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto found = std::find_if(row.chains.begin(), row.chains.end(),
        [&](const IKChain& chain) { return chain.targetName == c.text[0]; });
    IKChain* chain = found != row.chains.end() && found->type == IKSolverType::FootPlace ? &*found : nullptr;
    if (selector == IKSolverSelector::GET_FOOT_SETTINGS) {
        ReadFootSettings(chain, c.output);
    } else if (selector == IKSolverSelector::GET_FOOT_STATE) {
        ReadFootState(chain, c.output);
    } else {
        WriteFootSettings(c, chain, c.output);
    }
    return c.Complete();
}

/// @brief IKSolver: チェーンごとの有効・重み・目標・極点と、足接地 (FootPlace) の設定と実行時の状態。
ManagedBridgeStatus RunIKService(ComponentCall& c, IKSolverComponent& row)
{
    const auto selector = static_cast<IKSolverSelector>(c.index);
    auto ik = c.Proxied<ScriptIKProxy>();
    switch (selector) {
    case IKSolverSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case IKSolverSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { ik.SetEnabled(c.integer != 0); });
    case IKSolverSelector::SET_ALL_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { ik.SetAllEnabled(c.integer != 0); });
    case IKSolverSelector::HAS_CHAIN:
        return c.Finish(c.NamedArgs(0), [&] { c.output.integer = ik.HasChain(c.text[0]); });
    case IKSolverSelector::GET_CHAIN_ENABLED:
        return c.Finish(c.NamedArgs(0), [&] { c.output.integer = ik.IsChainEnabled(c.text[0]); });
    case IKSolverSelector::GET_CHAIN_WEIGHT:
        return c.Finish(c.NamedArgs(0), [&] { c.output.values = {ik.GetChainWeight(c.text[0])}; });
    case IKSolverSelector::SET_CHAIN_ENABLED:
        return c.Finish(c.NamedArgs(0, IntegerMode::FLAG), [&] { ik.SetChainEnabled(c.text[0], c.integer != 0); });
    case IKSolverSelector::SET_CHAIN_WEIGHT:
        return c.Finish(c.NamedArgs(1), [&] { ik.SetChainWeight(c.text[0], c.values[0]); });
    case IKSolverSelector::SET_CHAIN_TARGET:
        return c.Finish(c.NamedArgs(0, IntegerMode::ZERO, true), [&] { ik.SetChainTarget(c.text[0], c.RelatedId()); });
    case IKSolverSelector::SET_CHAIN_POLE:
        return c.Finish(c.NamedArgs(0, IntegerMode::ZERO, true), [&] { ik.SetChainPole(c.text[0], c.RelatedId()); });
    case IKSolverSelector::GET_FOOT_SETTINGS:
    case IKSolverSelector::SET_FOOT_SETTINGS:
    case IKSolverSelector::GET_FOOT_STATE:
        return RunIKFootService(c, row, selector);
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief Ragdoll の読み取り: 状態と各種の数を結果へ詰める。
ManagedBridgeStatus ReadRagdollService(ComponentCall& c, RagdollComponent& row, RagdollSelector selector)
{
    if (!c.Args(0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto ragdoll = c.Proxied<ScriptRagdollProxy>();
    ManagedServiceResult& out = c.output;
    switch (selector) {
    case RagdollSelector::GET_ENABLED:
        out.integer = row.enabled;
        break;
    case RagdollSelector::GET_IS_ACTIVE:
        out.integer = ragdoll.IsActive();
        break;
    case RagdollSelector::GET_IS_STANDING:
        out.integer = ragdoll.IsStanding();
        break;
    case RagdollSelector::GET_WEIGHT:
        out.values = {ragdoll.GetWeight()};
        break;
    case RagdollSelector::GET_DEVIATION:
        out.values = {ragdoll.GetDeviation()};
        break;
    case RagdollSelector::GET_STATUS:
        if (static_cast<int>(row.runtimeStatus) < 0 || static_cast<int>(row.runtimeStatus) > 8) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        out.text = {ragdoll.GetStatus()};
        break;
    case RagdollSelector::GET_PARTICLE_COUNT:
        out.integer = ragdoll.GetParticleCount();
        break;
    case RagdollSelector::GET_SATURATED_JOINT_COUNT:
        out.integer = ragdoll.GetSaturatedJointCount();
        break;
    case RagdollSelector::GET_LIMITED_JOINT_COUNT:
        out.integer = ragdoll.GetLimitedJointCount();
        break;
    case RagdollSelector::GET_CONTACT_COUNT:
        out.integer = ragdoll.GetContactCount();
        break;
    case RagdollSelector::GET_UNMATCHED_BONE_COUNT:
        out.integer = ragdoll.GetUnmatchedBoneCount();
        break;
    case RagdollSelector::GET_ROOT_COUNT:
        out.integer = ragdoll.GetRootCount();
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return c.Complete();
}

/// @brief Ragdoll の開始・終了と外力・衝撃の書き込み。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus WriteRagdollMotion(ComponentCall& c, RagdollSelector selector)
{
    auto ragdoll = c.Proxied<ScriptRagdollProxy>();
    const auto& v = c.values;
    switch (selector) {
    case RagdollSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { ragdoll.SetEnabled(c.integer != 0); });
    case RagdollSelector::BEGIN:
        return c.Finish(c.Args(3) && !(v[0] < 0) && !(v[1] < 0) && !(v[1] > 1) && !(v[2] < 0), [&] { ragdoll.Begin(v[0], v[1], v[2]); });
    case RagdollSelector::BEGIN_ACTIVE:
        return c.Finish(c.Args(1) && !(v[0] < 0), [&] { ragdoll.BeginActive(v[0]); });
    case RagdollSelector::END:
        return c.Finish(c.Args(0), [&] { ragdoll.End(); });
    case RagdollSelector::PUSH:
        return c.Finish(c.Args(3), [&] { ragdoll.Push(c.V3()); });
    case RagdollSelector::PUSH_ANGULAR:
        return c.Finish(c.Args(3), [&] { ragdoll.PushAngular(c.V3()); });
    case RagdollSelector::PUSH_AT:
        return c.Finish(c.Args(7) && !(v[6] < 0), [&] { ragdoll.PushAt(c.V3(), c.V3(3), v[6]); });
    case RagdollSelector::PUSH_ANGULAR_AT:
        return c.Finish(c.Args(7) && !(v[6] < 0), [&] { ragdoll.PushAngularAt(c.V3(), c.V3(3), v[6]); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief Ragdoll の根の骨と、重力・崩壊・ブレンド・回復・筋力・立位保護の設定。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus WriteRagdollDynamics(ComponentCall& c, RagdollSelector selector)
{
    auto ragdoll = c.Proxied<ScriptRagdollProxy>();
    const auto& v = c.values;
    const auto& text = c.text;
    switch (selector) {
    case RagdollSelector::SET_ROOT:
        return c.Finish(c.Args(0, 1, IntegerMode::INDEX) && !(text[0].find('\0') != std::string::npos),
            [&] { ragdoll.SetRoot(text[0].c_str(), static_cast<int>(c.integer)); });
    case RagdollSelector::SET_ROOTS:
        return c.Finish(c.Args(0, ANY_TEXT, IntegerMode::INDEX) && Names(text),
            [&] { ragdoll.SetRoots(std::vector<std::string>(text.begin(), text.end()), static_cast<int>(c.integer)); });
    case RagdollSelector::SET_GRAVITY:
        return c.Finish(c.Args(1), [&] { ragdoll.SetGravity(v[0]); });
    case RagdollSelector::SET_COLLAPSE:
        return c.Finish(c.Args(1), [&] { ragdoll.SetCollapse(v[0]); });
    case RagdollSelector::SET_BLEND:
        return c.Finish(c.Args(2), [&] { ragdoll.SetBlend(v[0], v[1]); });
    case RagdollSelector::SET_RECOVERY:
        return c.Finish(c.Args(2), [&] { ragdoll.SetRecovery(v[0], v[1]); });
    case RagdollSelector::SET_MUSCLE:
        return c.Finish(c.Args(3), [&] { ragdoll.SetMuscle(v[0], v[1], v[2]); });
    case RagdollSelector::SET_STANDING_GUARD:
        return c.Finish(c.Args(2, 0, IntegerMode::FLAG), [&] { ragdoll.SetStandingGuard(c.integer != 0, v[0], v[1]); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief Ragdoll のプロファイル・除外ブランチ・根の固定・接触・地面・物理アセット・表面の設定。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus WriteRagdollSetup(ComponentCall& c, RagdollComponent& row, RagdollSelector selector)
{
    auto ragdoll = c.Proxied<ScriptRagdollProxy>();
    const auto& v = c.values;
    const auto& text = c.text;
    switch (selector) {
    case RagdollSelector::SET_PROFILE:
        return c.Finish(c.Args(0, 0, IntegerMode::INDEX) && !(c.integer > 1),
            [&] { ragdoll.SetProfile(static_cast<ScriptRagdollProfile>(c.integer)); });
    case RagdollSelector::SET_EXCLUDED_BRANCHES:
        return c.Finish(c.Args(0, ANY_TEXT) && Names(text),
            [&] { ragdoll.SetExcludedBranches(std::vector<std::string>(text.begin(), text.end())); });
    case RagdollSelector::SET_ROOT_ANCHOR:
        return c.Finish(c.Args(3), [&] { ragdoll.SetRootAnchor(v[0], v[1], v[2]); });
    case RagdollSelector::SET_CONTACTS:
        return c.Finish(c.Args(0, 0, IntegerMode::MASK) && !(c.integer > 15), [&] {
            ragdoll.SetContacts((c.integer & 1) != 0, (c.integer & 2) != 0, (c.integer & 4) != 0, (c.integer & 8) != 0);
        });
    case RagdollSelector::SET_GROUND_PLANE:
        return c.Finish(c.Args(1, 0, IntegerMode::FLAG), [&] { ragdoll.SetGroundPlane(c.integer != 0, v[0]); });
    case RagdollSelector::SET_PHYSICS_ASSET:
        return c.Finish(c.Args(0, 1) && !(text[0].find('\0') != std::string::npos), [&] { row.physicsAssetPath = text[0]; });
    case RagdollSelector::SET_SURFACE:
        return c.Finish(c.Args(3) && !(v[0] < 0) && !(v[1] < 0) && !(v[2] < 0) && !(v[2] > 1), [&] {
            row.staticFriction = v[0];
            row.friction = v[1];
            row.restitution = v[2];
        });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief ボディごとの駆動の設定 (SET_BODY_DRIVE) と解除 (CLEAR_BODY_DRIVE)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus WriteRagdollBodyDrive(ComponentCall& c, RagdollComponent& row, RagdollSelector selector)
{
    const auto& v = c.values;
    const std::string* bone = c.text.empty() ? nullptr : &c.text[0];
    if (selector == RagdollSelector::CLEAR_BODY_DRIVE) {
        return c.Finish(c.NamedArgs(0), [&] {
            c.output.integer = row.runtime.rig && row.runtime.rig->ClearBodyDrive(*bone);
            if (c.output.integer) {
                std::erase_if(row.runtime.driveOverrides, [&](const auto& d) { return d.bone == *bone; });
            }
        });
    }
    if (selector != RagdollSelector::SET_BODY_DRIVE) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return c.Finish(c.NamedArgs(7, IntegerMode::MASK) && c.integer <= 3 && NoneNegative(v), [&] {
        RagdollBodyDrive settings;
        settings.enabled = (c.integer & 1) != 0;
        settings.space = (c.integer & 2) != 0 ? RagdollDriveSpace::WORLD : RagdollDriveSpace::PARENT;
        settings.linearFrequency = v[0];
        settings.angularFrequency = v[1];
        settings.linearDampingRatio = v[2];
        settings.angularDampingRatio = v[3];
        settings.maxForce = v[4];
        settings.maxTorque = v[5];
        settings.targetVelocityMultiplier = v[6];
        c.output.integer = row.runtime.rig && row.runtime.rig->SetBodyDrive(*bone, settings);
        if (c.output.integer) {
            auto& overrides = row.runtime.driveOverrides;
            auto it = std::find_if(overrides.begin(), overrides.end(), [&](const auto& drive) { return drive.bone == *bone; });
            if (it == overrides.end()) {
                overrides.push_back({*bone, settings});
            } else {
                it->settings = settings;
            }
        }
    });
}

/// @brief Ragdoll の書き込み。4 つの書き込み群へ順に振り、どれも担当しなければ UNSUPPORTED。
ManagedBridgeStatus WriteRagdollService(ComponentCall& c, RagdollComponent& row, RagdollSelector selector)
{
    ManagedBridgeStatus status = WriteRagdollMotion(c, selector);
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = WriteRagdollDynamics(c, selector);
    }
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = WriteRagdollSetup(c, row, selector);
    }
    if (status == ManagedBridgeStatus::UNSUPPORTED) {
        status = WriteRagdollBodyDrive(c, row, selector);
    }
    return status;
}

/// @brief Ragdoll: 有効化・開始・終了・外力・各種設定。部位ごとの操作は RunRagdollControls、骨名の転送は ManagedRagdollTransfers が担当する。
ManagedBridgeStatus RunRagdollService(ComponentCall& c, RagdollComponent& row)
{
    const auto selector = static_cast<RagdollSelector>(c.index);
    if (selector == RagdollSelector::SET_SIMULATION) {
        const int steps = static_cast<int>(c.integer & 127);
        if (!c.Args(2, 0, IntegerMode::MASK) || c.integer > 255 || steps < 1 || steps > 64 || c.values[0] < 0.0f || c.values[1] < 0.0f) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        row.substeps = steps;
        row.linearDrag = c.values[0];
        row.angularDrag = c.values[1];
        row.allowRest = (c.integer & 128) != 0;
        return c.Complete();
    }
    // 部位ごとの操作 (目標・外力・把持・観測・ドライブ) は RunRagdollControls が担当し、担当外の selector では nullopt を返す。
    if (const auto bodyStatus = RunRagdollControls(row, RagdollControlInput{c.target, c.related, c.integer, c.values, c.text}, selector, c.output)) {
        return *bodyStatus != ManagedBridgeStatus::OK ? *bodyStatus : c.Complete();
    }
    return c.read ? ReadRagdollService(c, row, selector) : WriteRagdollService(c, row, selector);
}

/// @brief SpringBone: チェーンの生成・有効・重み・ばね・制限・外力。
ManagedBridgeStatus RunSpringBoneService(ComponentCall& c, SpringBoneComponent& row)
{
    const auto selector = static_cast<SpringBoneSelector>(c.index);
    auto bone = c.Proxied<ScriptSpringBoneProxy>();
    const auto& v = c.values;
    const auto& name = c.text;
    switch (selector) {
    case SpringBoneSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case SpringBoneSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { bone.SetEnabled(c.integer != 0); });
    case SpringBoneSelector::ENSURE_CHAIN:
        return c.Finish(c.NamedArgs(0, IntegerMode::INDEX), [&] { bone.EnsureChain(name[0], static_cast<int>(c.integer)); });
    case SpringBoneSelector::HAS_CHAIN:
        return c.Finish(c.NamedArgs(0), [&] { c.output.integer = bone.HasChain(name[0]); });
    case SpringBoneSelector::GET_CHAIN_ENABLED:
        return c.Finish(c.NamedArgs(0), [&] { c.output.integer = bone.IsChainEnabled(name[0]); });
    case SpringBoneSelector::GET_WEIGHT:
        return c.Finish(c.NamedArgs(0), [&] { c.output.values = {bone.GetWeight(name[0])}; });
    case SpringBoneSelector::SET_CHAIN_ENABLED:
        return c.Finish(c.NamedArgs(0, IntegerMode::FLAG), [&] { bone.SetChainEnabled(name[0], c.integer != 0); });
    case SpringBoneSelector::SET_WEIGHT:
        return c.Finish(c.NamedArgs(1), [&] { bone.SetWeight(name[0], v[0]); });
    case SpringBoneSelector::SET_LIMIT_ANGLE:
        return c.Finish(c.NamedArgs(1), [&] { bone.SetLimitAngle(name[0], v[0]); });
    case SpringBoneSelector::SET_RADIUS:
        return c.Finish(c.NamedArgs(1), [&] { bone.SetRadius(name[0], v[0]); });
    case SpringBoneSelector::SET_SPRING:
        return c.Finish(c.NamedArgs(2), [&] { bone.SetSpring(name[0], v[0], v[1]); });
    case SpringBoneSelector::SET_FORCE:
        return c.Finish(c.NamedArgs(4), [&] { bone.SetForce(name[0], c.V3(), v[3]); });
    case SpringBoneSelector::CLEAR_FORCE:
        return c.Finish(c.NamedArgs(0), [&] { bone.ClearForce(name[0]); });
    case SpringBoneSelector::RESET_ALL:
        return c.Finish(c.Args(0), [&] { bone.ResetAll(); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// UIAnimator の Tween 開始 selector の停止チャンネル番号順 (C# の UITweenChannel: COLOR, POSITION, SCALE, ROTATION, FILL, MATERIAL)。
constexpr void (UIAnimator::* UI_STOP_CHANNELS[])() = {&UIAnimator::StopColor, &UIAnimator::StopPosition, &UIAnimator::StopScale,
    &UIAnimator::StopRotation, &UIAnimator::StopFill, &UIAnimator::StopMaterial};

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

/// @brief UIAnimator の Tween の再生。チャンネルごとに、イージング・ループ・往復の指定を取り出して開始する。
ManagedBridgeStatus PlayUIAnimator(ComponentCall& c, UIAnimator& row, UIAnimatorSelector selector)
{
    const bool material = selector == UIAnimatorSelector::PLAY_MATERIAL_FLOAT;
    const bool valid = c.Args(UIAnimatorPlayFloatCount(selector), material ? 1 : 0, IntegerMode::MASK) && c.integer <= 15
        && !(c.values.back() < 0) && (!material || !c.text[0].empty());
    return c.Finish(valid, [&] {
        const auto& v = c.values;
        const auto easing = static_cast<UIEasingType>(c.integer & 3);
        const bool loop = (c.integer & 4) != 0;
        const bool pingPong = (c.integer & 8) != 0;
        switch (selector) {
        case UIAnimatorSelector::PLAY_COLOR:
            row.PlayColor({v[0], v[1], v[2], v[3]}, {v[4], v[5], v[6], v[7]}, v[8], easing, loop, pingPong);
            break;
        case UIAnimatorSelector::PLAY_POSITION:
            row.PlayPosition({v[0], v[1]}, {v[2], v[3]}, v[4], easing, loop, pingPong);
            break;
        case UIAnimatorSelector::PLAY_SCALE:
            row.PlayScale({v[0], v[1]}, {v[2], v[3]}, v[4], easing, loop, pingPong);
            break;
        case UIAnimatorSelector::PLAY_ROTATION:
            row.PlayRotation(v[0], v[1], v[2], easing, loop, pingPong);
            break;
        case UIAnimatorSelector::PLAY_FILL:
            row.PlayFill(v[0], v[1], v[2], easing, loop, pingPong);
            break;
        default:
            row.PlayMaterialFloat(c.text[0], v[0], v[1], v[2], {easing, loop, pingPong});
            break;
        }
    });
}

/// @brief UIAnimator: UI の Tween (色・位置・拡縮・回転・塗り・材質) の開始と停止。
ManagedBridgeStatus RunUIAnimatorService(ComponentCall& c, UIAnimator& row)
{
    const auto selector = static_cast<UIAnimatorSelector>(c.index);
    switch (selector) {
    case UIAnimatorSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case UIAnimatorSelector::GET_IS_PLAYING:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.IsPlaying(); });
    case UIAnimatorSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { row.enabled = c.integer != 0; });
    case UIAnimatorSelector::PLAY_COLOR:
    case UIAnimatorSelector::PLAY_POSITION:
    case UIAnimatorSelector::PLAY_SCALE:
    case UIAnimatorSelector::PLAY_ROTATION:
    case UIAnimatorSelector::PLAY_FILL:
    case UIAnimatorSelector::PLAY_MATERIAL_FLOAT:
        return PlayUIAnimator(c, row, selector);
    case UIAnimatorSelector::SET_DELAY:
        return c.Finish(c.Args(1) && !(c.values[0] < 0), [&] { row.SetDelay(c.values[0]); });
    case UIAnimatorSelector::STOP_ALL:
        return c.Finish(c.Args(0), [&] { row.StopAll(); });
    case UIAnimatorSelector::STOP_CHANNEL:
        return c.Finish(c.Args(0, 0, IntegerMode::INDEX) && c.integer <= 5, [&] { (row.*UI_STOP_CHANNELS[c.integer])(); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief NavMeshPatrol: 巡回の有効・モード・待ち時間・経由点の編集。
ManagedBridgeStatus RunPatrolService(ComponentCall& c, NavMeshPatrolComponent& row)
{
    const auto selector = static_cast<NavMeshPatrolSelector>(c.index);
    auto patrol = c.Proxied<ScriptPatrolProxy>();
    const int mode = static_cast<int>(row.mode);
    switch (selector) {
    case NavMeshPatrolSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case NavMeshPatrolSelector::GET_CURRENT_INDEX:
        return c.Finish(c.Args(0), [&] { c.output.integer = patrol.GetCurrentIndex(); });
    case NavMeshPatrolSelector::GET_WAYPOINT_COUNT:
        return c.Finish(c.Args(0), [&] { c.output.integer = static_cast<int64_t>(patrol.GetWaypointCount()); });
    case NavMeshPatrolSelector::GET_MODE:
        return c.Finish(c.Args(0) && mode >= 0 && mode <= 1, [&] { c.output.integer = mode; });
    case NavMeshPatrolSelector::GET_WAIT_TIME:
        return c.Finish(c.Args(0), [&] { c.output.values = {row.waitTime}; });
    case NavMeshPatrolSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { patrol.SetEnabled(c.integer != 0); });
    case NavMeshPatrolSelector::SET_MODE:
        return c.Finish(c.Args(0, 0, IntegerMode::INDEX) && !(c.integer > 1),
            [&] { patrol.SetMode(static_cast<ScriptPatrolMode>(c.integer)); });
    case NavMeshPatrolSelector::SET_WAIT_TIME:
        return c.Finish(c.Args(1), [&] { patrol.SetWaitTime(c.values[0]); });
    case NavMeshPatrolSelector::CLEAR_WAYPOINTS:
        return c.Finish(c.Args(0), [&] { patrol.ClearWaypoints(); });
    case NavMeshPatrolSelector::ADD_WAYPOINT:
        return c.Finish(c.Args(5), [&] { patrol.AddWaypoint(c.V3(), c.values[3], c.values[4]); });
    case NavMeshPatrolSelector::SET_WAYPOINT:
        return c.Finish(c.Args(3, 0, IntegerMode::INDEX),
            [&] { c.output.integer = patrol.SetWaypoint(static_cast<size_t>(c.integer), c.V3()); });
    case NavMeshPatrolSelector::RESTART:
        return c.Finish(c.Args(0, 0, IntegerMode::INDEX), [&] { patrol.Restart(static_cast<size_t>(c.integer)); });
    case NavMeshPatrolSelector::GET_WAYPOINT:
        return c.Finish(c.Args(0, 0, IntegerMode::INDEX), [&] {
            math::Vector3 point;
            c.output.integer = patrol.GetWaypoint(static_cast<size_t>(c.integer), point);
            if (c.output.integer) {
                c.output.values = {point.x, point.y, point.z};
            }
        });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief SplineFollower の読み取り (有効・再生・速度・位置・巻き戻し・向き・逆走・対象のスプライン)。担当外の selector は UNSUPPORTED。
ManagedBridgeStatus ReadSplineFollowerService(ComponentCall& c, SplineFollowerComponent& row, SplineFollowerSelector selector)
{
    const int wrapMode = static_cast<int>(row.wrapMode);
    switch (selector) {
    case SplineFollowerSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case SplineFollowerSelector::GET_IS_PLAYING:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.playing; });
    case SplineFollowerSelector::GET_SPEED:
        return c.Finish(c.Args(0), [&] { c.output.values = {row.speed}; });
    case SplineFollowerSelector::GET_NORMALIZED_POSITION:
        return c.Finish(c.Args(0), [&] { c.output.values = {row.normalizedPosition}; });
    case SplineFollowerSelector::GET_WRAP_MODE:
        return c.Finish(c.Args(0) && wrapMode >= 0 && wrapMode <= 2, [&] { c.output.integer = wrapMode; });
    case SplineFollowerSelector::GET_ORIENT_TO_PATH:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.orientToPath; });
    case SplineFollowerSelector::GET_REVERSE:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.reverse; });
    case SplineFollowerSelector::GET_SPLINE_OBJECT:
        return c.Finish(c.Args(0), [&] { c.output.object = row.spline.Resolve(c.scene); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief SplineFollower: スプライン追従の再生・一時停止・速度・位置・巻き戻し・対象スプラインの設定。
ManagedBridgeStatus RunSplineFollowerService(ComponentCall& c, SplineFollowerComponent& row)
{
    const auto selector = static_cast<SplineFollowerSelector>(c.index);
    auto gameplay = c.Proxied<ScriptGameplayProxy>();
    switch (selector) {
    case SplineFollowerSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { row.enabled = c.integer != 0; });
    case SplineFollowerSelector::PLAY:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { c.output.integer = gameplay.PlaySpline(c.integer != 0); });
    case SplineFollowerSelector::SET_ORIENT_TO_PATH:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { row.orientToPath = c.integer != 0; });
    case SplineFollowerSelector::SET_REVERSE:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { row.reverse = c.integer != 0; });
    case SplineFollowerSelector::SET_SPEED:
        return c.Finish(c.Args(1), [&] { row.speed = c.values[0]; });
    case SplineFollowerSelector::SET_NORMALIZED_POSITION:
        return c.Finish(c.Args(1), [&] { c.output.integer = gameplay.SetSplinePosition(c.values[0]); });
    case SplineFollowerSelector::PAUSE:
        return c.Finish(c.Args(0), [&] { c.output.integer = gameplay.PauseSpline(); });
    case SplineFollowerSelector::SET_WRAP_MODE:
        return c.Finish(c.Args(0, 0, IntegerMode::INDEX) && !(c.integer > 2),
            [&] { row.wrapMode = static_cast<SplineWrapMode>(c.integer); });
    case SplineFollowerSelector::BIND_SPLINE:
        return c.Finish(c.Args(0, 0, IntegerMode::ZERO, true) && !(c.related && !c.related->GetComponent<SplineComponent>()),
            [&] { row.spline.id = c.RelatedId(); });
    default:
        return ReadSplineFollowerService(c, row, selector);
    }
}

/// @brief CameraShake: カメラ揺れの再生・停止・設定。
ManagedBridgeStatus RunCameraShakeService(ComponentCall& c, CameraShakeComponent& row)
{
    switch (static_cast<CameraShakeSelector>(c.index)) {
    case CameraShakeSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case CameraShakeSelector::GET_IS_PLAYING:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.playing; });
    case CameraShakeSelector::GET_ELAPSED:
        return c.Finish(c.Args(0), [&] { c.output.values = {row.elapsed}; });
    case CameraShakeSelector::GET_SETTINGS:
        return c.Finish(c.Args(0), [&] {
            c.output.values = {row.amplitude, row.rotationAmplitudeDegrees, row.frequency, row.duration, row.falloffPower};
        });
    case CameraShakeSelector::GET_SEED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.seed; });
    case CameraShakeSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { row.enabled = c.integer != 0; });
    case CameraShakeSelector::PLAY:
        return c.Finish(c.Args(2, 0, IntegerMode::SIGNED), [&] {
            c.output.integer = c.Proxied<ScriptGameplayProxy>().StartCameraShake(c.values[0], c.values[1], static_cast<int>(c.integer));
        });
    case CameraShakeSelector::STOP:
        return c.Finish(c.Args(0), [&] { row.playing = false; });
    case CameraShakeSelector::CONFIGURE:
        return c.Finish(c.Args(3) && NoneNegative(c.values), [&] {
            row.rotationAmplitudeDegrees = c.values[0];
            row.frequency = c.values[1];
            row.falloffPower = c.values[2];
        });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief VirtualCamera: 優先度・視野角・ブレンド時間の読み書き。
ManagedBridgeStatus RunVirtualCameraService(ComponentCall& c, VirtualCameraComponent& row)
{
    switch (static_cast<VirtualCameraSelector>(c.index)) {
    case VirtualCameraSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case VirtualCameraSelector::GET_IS_ACTIVE:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.active; });
    case VirtualCameraSelector::GET_PRIORITY:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.priority; });
    case VirtualCameraSelector::GET_FIELD_OF_VIEW:
        return c.Finish(c.Args(0), [&] { c.output.values = {row.fovY}; });
    case VirtualCameraSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { row.enabled = c.integer != 0; });
    case VirtualCameraSelector::SET_PRIORITY:
        return c.Finish(c.Args(0, 0, IntegerMode::SIGNED), [&] {
            c.output.integer = c.Proxied<ScriptGameplayProxy>().SetVirtualCameraPriority(static_cast<int>(c.integer));
        });
    case VirtualCameraSelector::SET_FIELD_OF_VIEW:
        return c.Finish(c.Args(1), [&] { row.fovY = std::clamp(c.values[0], 1.0f, 179.0f); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief AudioMixerSend: 送り先バスと送り量の読み書き。
ManagedBridgeStatus RunAudioMixerSendService(ComponentCall& c, AudioMixerSendComponent& row)
{
    switch (static_cast<AudioMixerSendSelector>(c.index)) {
    case AudioMixerSendSelector::GET_ENABLED:
        return c.Finish(c.Args(0), [&] { c.output.integer = row.enabled; });
    case AudioMixerSendSelector::GET_BUS:
        return c.Finish(c.Args(0), [&] { c.output.text = {row.busName}; });
    case AudioMixerSendSelector::GET_LEVEL:
        return c.Finish(c.Args(0), [&] { c.output.values = {row.sendLevel}; });
    case AudioMixerSendSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { row.enabled = c.integer != 0; });
    case AudioMixerSendSelector::SET_SEND:
        return c.Finish(c.NamedArgs(1), [&] {
            c.output.integer = c.Proxied<ScriptGameplayProxy>().SetAudioMixerSend(c.text[0], c.values[0]);
        });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief FlowField の先頭の力場の読み取り: 有効状態・種類・強さ・範囲・方向・乱流・チャンネル。
ManagedBridgeStatus ReadFlowFieldService(ComponentCall& c, const FlowFieldSettings& force, FlowFieldSelector selector)
{
    if (!c.Args(0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ManagedServiceResult& out = c.output;
    switch (selector) {
    case FlowFieldSelector::GET_ENABLED:
        out.integer = force.enabled;
        break;
    case FlowFieldSelector::GET_TYPE: {
        const int type = static_cast<int>(force.fieldType);
        if (type < 0 || type > 6) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        out.integer = type;
        break;
    }
    case FlowFieldSelector::GET_SPEED:
        out.values = {force.strength};
        break;
    case FlowFieldSelector::GET_RADIUS:
        out.values = {force.radius};
        break;
    case FlowFieldSelector::GET_DIRECTION:
        out.values = {force.direction.x, force.direction.y, force.direction.z};
        break;
    case FlowFieldSelector::GET_TURBULENCE:
        out.values = {force.noiseFrequency, force.noiseSpeed};
        break;
    case FlowFieldSelector::GET_CHANNELS:
        out.integer = force.channels;
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return c.Complete();
}

/// @brief FlowField の先頭の力場の書き込み。各項目を検査してから ScriptFlowFieldProxy で反映する。
ManagedBridgeStatus WriteFlowFieldService(ComponentCall& c, FlowFieldSelector selector)
{
    auto flow = c.Proxied<ScriptFlowFieldProxy>();
    const auto& v = c.values;
    switch (selector) {
    case FlowFieldSelector::SET_ENABLED:
        return c.Finish(c.Args(0, 0, IntegerMode::FLAG), [&] { flow.SetEnabled(c.integer != 0); });
    case FlowFieldSelector::SET_TYPE:
        return c.Finish(c.Args(0, 0, IntegerMode::INDEX) && !(c.integer > 4),
            [&] { flow.SetType(static_cast<ScriptFlowFieldType>(c.integer)); });
    case FlowFieldSelector::SET_SPEED:
        return c.Finish(c.Args(1), [&] { flow.SetSpeed(v[0]); });
    case FlowFieldSelector::SET_RADIUS:
        return c.Finish(c.Args(2), [&] { flow.SetRadius(v[0], v[1]); });
    case FlowFieldSelector::SET_DIRECTION:
        return c.Finish(c.Args(3), [&] { flow.SetDirection(c.V3()); });
    case FlowFieldSelector::SET_TURBULENCE:
        return c.Finish(c.Args(2), [&] { flow.SetTurbulence(v[0], v[1]); });
    case FlowFieldSelector::SET_CHANNELS:
        return c.Finish(c.Args(0, 0, IntegerMode::MASK), [&] { flow.SetChannels(static_cast<uint32_t>(c.integer)); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// @brief FlowField: 先頭の力場の種類・強さ・範囲・方向・乱流・チャンネルの読み書き。
ManagedBridgeStatus RunFlowFieldService(ComponentCall& c, FlowField& row)
{
    const auto selector = static_cast<FlowFieldSelector>(c.index);
    if (selector == FlowFieldSelector::GET_FORCE_COUNT) {
        return c.Finish(c.Args(0), [&] { c.output.integer = static_cast<int64_t>(row.forces.size()); });
    }
    if (row.forces.empty()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    return c.read ? ReadFlowFieldService(c, row.forces.front(), selector) : WriteFlowFieldService(c, selector);
}

/// op から、その op のサービスを実行する関数への表。
using ComponentHandler = ManagedBridgeStatus (*)(ComponentCall&);
struct ComponentRoute {
    ManagedBridgeOp op;          ///< 要求の op。
    ComponentHandler handler;    ///< row を引いてから selector ごとの処理を行う関数。
};
constexpr ComponentRoute COMPONENT_ROUTES[] = {
    {ManagedBridgeOp::SERVICE_MOTION_WARP, &WithRow<MotionWarpComponent, ManagedNativeComponentKind::MOTION_WARP, RunMotionWarpService>},
    {ManagedBridgeOp::SERVICE_IK, &WithRow<IKSolverComponent, ManagedNativeComponentKind::IK_SOLVER, RunIKService>},
    {ManagedBridgeOp::SERVICE_RAGDOLL, &WithRow<RagdollComponent, ManagedNativeComponentKind::RAGDOLL, RunRagdollService>},
    {ManagedBridgeOp::SERVICE_SPRING_BONE, &WithRow<SpringBoneComponent, ManagedNativeComponentKind::SPRING_BONE, RunSpringBoneService>},
    {ManagedBridgeOp::SERVICE_UI_ANIMATOR, &WithRow<UIAnimator, ManagedNativeComponentKind::UI_ANIMATOR, RunUIAnimatorService>},
    {ManagedBridgeOp::SERVICE_PATROL, &WithRow<NavMeshPatrolComponent, ManagedNativeComponentKind::NAV_MESH_PATROL, RunPatrolService>},
    {ManagedBridgeOp::SERVICE_SPLINE_FOLLOWER, &WithRow<SplineFollowerComponent, ManagedNativeComponentKind::SPLINE_FOLLOWER, RunSplineFollowerService>},
    {ManagedBridgeOp::SERVICE_CAMERA_SHAKE, &WithRow<CameraShakeComponent, ManagedNativeComponentKind::CAMERA_SHAKE, RunCameraShakeService>},
    {ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA, &WithRow<VirtualCameraComponent, ManagedNativeComponentKind::VIRTUAL_CAMERA, RunVirtualCameraService>},
    {ManagedBridgeOp::SERVICE_AUDIO_MIXER_SEND, &WithRow<AudioMixerSendComponent, ManagedNativeComponentKind::AUDIO_MIXER_SEND, RunAudioMixerSendService>},
    {ManagedBridgeOp::SERVICE_FLOW_FIELD, &WithRow<FlowField, ManagedNativeComponentKind::FLOW_FIELD, RunFlowFieldService>},
};
} // namespace
/// 各サービスの selector は契約 (ManagedServiceSelectors.inl) の名前で扱う。
/// 読み取りか・実行条件の判定は属性表から先頭で 1 回行い、サービスごとの処理は引数の中身の検証と実行だけを行う。
ManagedBridgeStatus RunComponentServices(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const ManagedBridgeRequest& request = call.request;
    if (request.flags > 1 || !AllFinite(call.values)) {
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
    if (!IsManagedSelectorScopeAllowed(info->scope, call.fixedUpdate)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // op ごとの対象コンポーネントへ振り分ける。出力は成功したときだけ result へ移す。
    ComponentCall componentCall(call, result);
    for (const ComponentRoute& route : COMPONENT_ROUTES) {
        if (route.op == request.op) {
            return route.handler(componentCall);
        }
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}
} // namespace fbzz::scene::managed_detail
