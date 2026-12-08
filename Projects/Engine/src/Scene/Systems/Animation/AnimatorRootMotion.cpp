/// @file    AnimatorRootMotion.cpp
/// @brief   ルートモーションの解決・積算と、所有オブジェクトへの適用。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp から役割ごとに分けた。関数の中身と呼び出し順は変えていない。
#include "AnimatorSystemInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include "AnimatorBoneHierarchy.hpp"
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Asset/Animation/Clips/AnimationSampling.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptMotionWarpProxy.hpp>

namespace fbzz::scene {

using animator_detail::PropagateNonBoneChildTransforms;
using animator_detail::UpdateWorldTransform;
using asset::SampleVectorKeys;
using asset::SampleQuaternionKeys;


namespace animator_system_detail {

namespace {

bool ResolveAxis(RootMotionAxisOverride axisOverride, bool clipValue)
{
    switch (axisOverride) {
    case RootMotionAxisOverride::Disabled:
        return false;
    case RootMotionAxisOverride::Enabled:
        return true;
    case RootMotionAxisOverride::UseClip:
    default:
        return clipValue;
    }
}

/// @brief 1 クリップ分のルートモーション移動量。
struct RootMotionDelta {
    math::Vector3    position = math::Vector3::ZERO;
    math::Quaternion rotation = math::Quaternion::Identity();
};

/// @brief クリップの前フレームサンプルを取り出す。無ければ作る。
/// @note clip ポインタが同一性キー。LoadClips で clips を作り直すときはキャッシュごと破棄するので無効ポインタは残らない。
RootMotionClipSample& AcquireRootMotionSample(AnimatorComponent& animator,
                                              const asset::AnimationClip& clip)
{
    for (auto& sample : animator.rootMotionSamples)
        if (sample.clip == &clip) {
            return sample;
        }
    animator.rootMotionSamples.push_back(RootMotionClipSample{ &clip });
    return animator.rootMotionSamples.back();
}

/// @brief クリップ 1 本のルートモーションを前フレームからの差分として取り出す。
/// @note クリップごとに前回 tick を持つので、ブレンド構成が毎フレーム変わっても delta は連続する。
RootMotionDelta SampleClipRootMotion(AnimatorComponent& animator,
                                     const asset::AnimationClip& clip,
                                     const ResolvedRootMotion& resolved,
                                     double ticks,
                                     bool reverse,
                                     std::uint64_t frame)
{
    RootMotionDelta delta;
    if (!resolved.HasTrack() || !resolved.ExtractsAnyAxis()) {
        return delta;
    }

    const auto& track = clip.tracks[resolved.trackIndex];
    const auto samplePosition = [&](double t) {
        return SampleVectorKeys(track.positions, t, math::Vector3::ZERO, track.interp);
    };
    const auto sampleRotation = [&](double t) {
        return SampleQuaternionKeys(
            track.rotations, t, math::Quaternion::Identity(), track.interp);
    };

    RootMotionClipSample& sample = AcquireRootMotionSample(animator, clip);
    const math::Vector3 currentPosition = samplePosition(ticks);
    const math::Quaternion currentRotation = sampleRotation(ticks);

    // フェードイン直後のクリップは初回だけ寄与ゼロになるが、その時点の weight はほぼ 0 なので影響しない。
    const bool continuous = sample.frame + 1 == frame;
    if (continuous) {
        const double endTicks = clip.durationTicks > 0.0
            ? clip.durationTicks
            : clip.GetDurationSeconds() *
              (clip.ticksPerSecond > 0.0 ? clip.ticksPerSecond : 30.0);
        // 時刻が巻き戻っていればループ境界を跨いだとみなす。逆再生では大小関係が反転する。
        const bool wrapped = reverse ? (ticks > sample.ticks) : (ticks < sample.ticks);
        if (!wrapped) {
            delta.position = currentPosition - sample.position;
            delta.rotation = sample.rotation.Inverse() * currentRotation;
        } else if (!reverse) {
            delta.position = (samplePosition(endTicks) - sample.position)
                           + (currentPosition - samplePosition(0.0));
            delta.rotation = (sample.rotation.Inverse() * sampleRotation(endTicks))
                           * (sampleRotation(0.0).Inverse() * currentRotation);
        } else {
            delta.position = (samplePosition(0.0) - sample.position)
                           + (currentPosition - samplePosition(endTicks));
            delta.rotation = (sample.rotation.Inverse() * sampleRotation(0.0))
                           * (sampleRotation(endTicks).Inverse() * currentRotation);
        }
    }

    sample.ticks = ticks;
    sample.position = currentPosition;
    sample.rotation = currentRotation;
    sample.frame = frame;

    if (!resolved.applyXZ) {
        delta.position.x = delta.position.z = 0.0f;
    }
    if (!resolved.applyY) {
        delta.position.y = 0.0f;
    }
    if (!resolved.applyRotation) {
        delta.rotation = math::Quaternion::Identity();
    }
    delta.rotation = delta.rotation.Normalized();
    return delta;
}

/// @brief 今フレーム評価されなかったクリップのサンプルを捨てる。
/// @note 放置すると Animator が触った全クリップぶん配列が伸び続ける。
void PruneRootMotionSamples(AnimatorComponent& animator, std::uint64_t frame)
{
    animator.rootMotionSamples.erase(
        std::remove_if(animator.rootMotionSamples.begin(),
                       animator.rootMotionSamples.end(),
                       [frame](const RootMotionClipSample& sample) {
                           return sample.frame != frame;
                       }),
        animator.rootMotionSamples.end());
}

/// @brief 加重クリップ集合からルートモーションを合成する。位置は線形加重、回転は逐次 Slerp。
/// @note 姿勢ブレンドと同じ比率で混ぜる。移動量だけ支配クリップ 100% にすると足が滑る。
RootMotionDelta AccumulateRootMotion(AnimatorComponent& animator,
                                     const std::vector<WeightedClip>& clips,
                                     std::uint64_t frame)
{
    RootMotionDelta total;
    float accumulatedRotationWeight = 0.0f;
    bool hasRotation = false;

    for (const auto& weighted : clips) {
        if (!weighted.clip || weighted.weight <= math::EPSILON) {
            continue;
        }
        const RootMotionDelta delta = SampleClipRootMotion(
            animator, *weighted.clip, weighted.rootMotion,
            weighted.ticks, weighted.reverse, frame);

        total.position += delta.position * weighted.weight;

        if (!hasRotation) {
            total.rotation = delta.rotation;
            accumulatedRotationWeight = weighted.weight;
            hasRotation = true;
        } else {
            const float sum = accumulatedRotationWeight + weighted.weight;
            const float t = sum > math::EPSILON ? weighted.weight / sum : 0.0f;
            total.rotation =
                math::Quaternion::Slerp(total.rotation, delta.rotation, t).Normalized();
            accumulatedRotationWeight = sum;
        }
    }
    if (!hasRotation) {
        total.rotation = math::Quaternion::Identity();
    }
    return total;
}

/// @brief ルートモーションの適用先を owner からの相対パスで解決する。".." で親へ遡る。
/// @note Animator がメッシュ側の子に付く構成では、親を指さないと子だけ動いてずれていく。
/// @return 空パスまたは解決できないパスなら owner。
GameObject& ResolveRootMotionTarget(GameObject& owner, const std::string& path)
{
    if (path.empty()) {
        return owner;
    }

    GameObject* current = &owner;
    size_t begin = 0;
    while (begin < path.size()) {
        const size_t end = path.find('/', begin);
        const std::string part = path.substr(
            begin, end == std::string::npos ? std::string::npos : end - begin);
        begin = end == std::string::npos ? path.size() : end + 1;
        if (part.empty() || part == ".") {
            continue;
        }
        if (part == "..") {
            if (GameObject* parent = current->GetParent()) {
                current = parent;
            }
            continue;
        }
        GameObject* next = nullptr;
        for (int i = 0; i < current->GetChildCount(); ++i) {
            GameObject* child = current->GetChild(i);
            if (child && child->name == part) {
                next = child;
                break;
            }
        }
        if (!next) {
            return owner;
        }
        current = next;
    }
    return *current;
}

/// @brief target から owner までの親子チェーンの world を組み直す。
/// @note AnimatorSystem は Transform 伝播の後に走るので、放置するとボーンの world が 1 フレーム遅れる。
/// @note target が owner の祖先でなければ target 単体だけ更新する。
void RefreshWorldChain(GameObject& target, GameObject& owner)
{
    std::vector<GameObject*> chain;
    for (GameObject* go = &owner;; go = go->GetParent()) {
        chain.push_back(go);
        if (go == &target) {
            break;
        }
        if (!go->GetParent()) {
            chain.assign(1, &target);
            break;
        }
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        GameObject* go = *it;
        if (GameObject* parent = go->GetParent()) {
            UpdateWorldTransform(*go, parent->transform);
        }
        else {
            go->transform.worldPosition = go->transform.position;
            go->transform.worldRotation = go->transform.rotation;
            go->transform.worldScale = go->transform.scale;
        }
        PropagateNonBoneChildTransforms(*go);
    }
}

/// @brief クリップの移動量へ目標までの不足分を上乗せし、残り時間の終わりに目標へ着かせる。
/// @note BlendTree と遷移で総量を先読みできないので、毎フレーム誤差の dt/remaining を配る。remaining→0 で必ず収束する。
/// @note 置き換えでなく上乗せ。置き換えると区間中の緩急が消えて等速で滑る。
/// @param[in,out] localRotation 回転ワープを適用して書き戻す。
/// @return ワールド空間の位置補正量。呼び出し側が localDelta へも反映する。
math::Vector3 ApplyMotionWarp(MotionWarpComponent& warp,
                              const GameObject& target,
                              const math::Vector3& predictedWorldPosition,
                              math::Quaternion& localRotation,
                              float dt)
{
    MotionWarpTarget& goal = warp.target;
    warp.runtimeLastCorrection = math::Vector3::ZERO;
    if (!warp.enabled || !goal.active || dt <= math::EPSILON) {
        warp.runtimeRemainingDistance = 0.0f;
        return math::Vector3::ZERO;
    }

    const float alpha = math::Clamp01(dt / std::max(goal.remaining, dt));

    math::Vector3 correction = math::Vector3::ZERO;
    if (goal.warpPosition) {
        const math::Vector3 error = goal.position - predictedWorldPosition;
        correction = {
            error.x * math::Clamp01(goal.positionAxisWeight.x) * alpha,
            error.y * math::Clamp01(goal.positionAxisWeight.y) * alpha,
            error.z * math::Clamp01(goal.positionAxisWeight.z) * alpha,
        };
        if (goal.maxSpeed > 0.0f) {
            const float limit  = goal.maxSpeed * dt;
            const float length = correction.Length();
            if (length > limit && length > math::EPSILON) {
                correction = correction * (limit / length);
            }
        }
        warp.runtimeRemainingDistance = error.Length();
    }

    if (goal.warpRotation) {
        const math::Quaternion predicted =
            (target.transform.worldRotation * localRotation).Normalized();
        const math::Quaternion error = (predicted.Inverse() * goal.rotation).Normalized();
        localRotation = (localRotation *
            math::Quaternion::Slerp(math::Quaternion::Identity(), error, alpha)).Normalized();
    }

    goal.remaining -= dt;
    if (goal.remaining <= 0.0f) {
        goal.active    = false;
        goal.remaining = 0.0f;
        warp.runtimeRemainingDistance = 0.0f;
    }

    warp.runtimeLastCorrection = correction;
    return correction;
}

/// @brief 合成済み delta を Animator の出力へ書き、mode に応じて Transform / RigidBody へ適用する。
/// @pre ポーズ評価より前に呼ぶ (適用後の world でボーンを伝播させるため)。
void ApplyRootMotionResult(Scene& scene,
                           AnimatorComponent& animator,
                           GameObject& owner,
                           const RootMotionDelta& rawDelta,
                           float dt)
{
    const RootMotionSettings& settings = animator.rootMotion;

    animator.rootMotionDeltaPosition = math::Vector3::ZERO;
    animator.rootMotionDeltaRotation = math::Quaternion::Identity();
    animator.rootMotionWorldDelta = math::Vector3::ZERO;
    animator.rootMotionWorldVelocity = math::Vector3::ZERO;
    animator.rootMotionDeltaTime = dt;
    animator.rootMotionAppliedByEngine = false;
    if (!settings.Extracts()) {
        return;
    }

    GameObject& target = ResolveRootMotionTarget(owner, settings.targetPath);

    math::Vector3 localDelta = rawDelta.position * settings.positionScale;
    math::Quaternion localRotation = math::Quaternion::Slerp(
        math::Quaternion::Identity(), rawDelta.rotation,
        std::clamp(settings.rotationScale, 0.0f, 1.0f)).Normalized();

    // 適用前の worldRotation を基準にする。
    math::Vector3 worldDelta = target.transform.worldRotation * localDelta;

    if (auto* warp = owner.GetComponent<MotionWarpComponent>()) {
        if (warp->runtimeTargetSource == MotionWarpTargetSource::POINT_OBJECT
            && warp->targetPointMode == MotionWarpPointMode::LIVE) {
            static_cast<void>(RefreshLiveMotionWarpTarget(scene, owner.GetID(), *warp));
        }
        const math::Vector3 correction = ApplyMotionWarp(
            *warp, target, target.transform.worldPosition + worldDelta,
            localRotation, dt);
        if (correction.LengthSq() > 0.0f) {
            worldDelta = worldDelta + correction;
            localDelta = target.transform.worldRotation.Inverse() * worldDelta;
        }
    }

    animator.rootMotionDeltaPosition = localDelta;
    animator.rootMotionDeltaRotation = localRotation;
    animator.rootMotionWorldDelta = worldDelta;
    animator.rootMotionWorldVelocity =
        dt > math::EPSILON ? worldDelta / dt : math::Vector3::ZERO;

    switch (settings.mode) {
    case RootMotionMode::ApplyToTransform:
        target.transform.position += target.transform.rotation * localDelta;
        target.transform.rotation =
            (target.transform.rotation * localRotation).Normalized();
        RefreshWorldChain(target, owner);
        animator.rootMotionAppliedByEngine = true;
        break;

    case RootMotionMode::ApplyToRigidBody: {
        // 速度として渡す。Transform 直書きはテレポート扱いでスイープも押し戻しも無く壁を抜ける。
        auto* rb = target.GetComponent<RigidBodyComponent>();
        if (rb && rb->enabled && rb->rigidBody && dt > math::EPSILON) {
            math::Vector3 velocity = rb->rigidBody->GetVelocity();
            velocity.x = worldDelta.x / dt;
            velocity.z = worldDelta.z / dt;
            // Y はクリップが動かしているときだけ上書きし、それ以外は重力と衝突解決に任せる。
            if (std::fabs(worldDelta.y) > math::EPSILON) {
                velocity.y = worldDelta.y / dt;
            }
            rb->rigidBody->SetVelocity(velocity);
            animator.rootMotionAppliedByEngine = true;
        } else {
            // RigidBody 無し / dt 0 は Transform へフォールバックする。何もしないと移動だけ黙って消える。
            target.transform.position += target.transform.rotation * localDelta;
            animator.rootMotionAppliedByEngine = true;
        }
        // 回転は Transform で回す。次フレームの PhysicsSystem::SyncRigidBodies がボディへ書き戻す。
        target.transform.rotation =
            (target.transform.rotation * localRotation).Normalized();
        RefreshWorldChain(target, owner);
        break;
    }

    case RootMotionMode::ExtractOnly:
        // エンジンは動かさない。適用は OnAnimatorMove を受けた Script の責任。
        break;

    case RootMotionMode::None:
    default:
        break;
    }
}

/// @brief 抽出したルートモーションを同一フレーム内で OnAnimatorMove として Script へ通知する。
/// @note AnimatorSystem は LateUpdate なので、プロキシのポーリングだけだと OnUpdate は 1 フレーム前の delta を読む。
void DispatchAnimatorMove(GameObject& owner, const AnimatorComponent& animator)
{
    if (!animator.rootMotion.Extracts()) {
        return;
    }
    ScriptComponent* scripts = owner.GetComponent<ScriptComponent>();
    if (!scripts) {
        return;
    }

    RootMotionInfo info{};
    info.deltaPosition = animator.rootMotionDeltaPosition;
    info.deltaRotation = animator.rootMotionDeltaRotation;
    info.worldDeltaPosition = animator.rootMotionWorldDelta;
    info.worldVelocity = animator.rootMotionWorldVelocity;
    info.deltaTime = animator.rootMotionDeltaTime;
    info.appliedByEngine = animator.rootMotionAppliedByEngine;

    for (auto& entry : scripts->scripts)
        if (entry.script && entry.script->enabled) {
            entry.script->ExecuteProfiledCallback(&Script::OnAnimatorMove, info, ScriptCallbackKind::ANIMATOR_MOVE, "OnAnimatorMove");
        }
}

} // namespace

/// @brief Animator の設定とクリップから、そのクリップのルートモーション構成を確定する。
/// @note 抽出と除去は必ずここで一緒に決める。片方だけクリップ側フラグを読むと前進成分が消える。
ResolvedRootMotion ResolveRootMotion(const AnimatorComponent& animator,
                                     const asset::AnimationClip& clip)
{
    ResolvedRootMotion resolved;
    const RootMotionSettings& settings = animator.rootMotion;

    switch (settings.source) {
    case RootMotionSource::NodeName:
        resolved.trackIndex =
            asset::FindRootMotionTrackIndexByName(clip, settings.nodeName);
        break;
    case RootMotionSource::AutoDetect:
        // クリップ自身の指定を最優先し、無ければ候補名 → スケルトンルートで探す。
        resolved.trackIndex =
            clip.hasRootMotion && clip.rootMotionTrackIndex < clip.tracks.size()
            ? clip.rootMotionTrackIndex
            : asset::AutoDetectRootMotionTrackIndex(clip, animator.skeletonRootNodeName);
        break;
    case RootMotionSource::ClipDefined:
    default:
        if (clip.hasRootMotion) {
            resolved.trackIndex = clip.rootMotionTrackIndex;
        }
        break;
    }
    if (resolved.trackIndex >= clip.tracks.size()) {
        resolved.trackIndex = UINT32_MAX;
        return resolved;
    }

    const bool axisXZ = ResolveAxis(settings.applyXZ, clip.rootMotionApplyXZ);
    const bool axisY = ResolveAxis(settings.applyY, clip.rootMotionApplyY);
    const bool axisRotation =
        ResolveAxis(settings.applyRotation, clip.rootMotionApplyRotation);

    if (settings.Extracts()) {
        resolved.applyXZ = resolved.stripXZ = axisXZ;
        resolved.applyY = resolved.stripY = axisY;
        resolved.applyRotation = resolved.stripRotation = axisRotation;
        return resolved;
    }

    // mode == None。Strip はその場再生 (旧 applyRootMotion=false 相当)、Keep は DCC どおりルートごと前進する。
    if (settings.poseMode == RootMotionPoseMode::Strip) {
        resolved.stripXZ = axisXZ;
        resolved.stripY = axisY;
        resolved.stripRotation = axisRotation;
    } else {
        resolved.trackIndex = UINT32_MAX;
    }
    return resolved;
}

/// @brief ルートモーションの抽出・適用・Script 通知をまとめて行う。
/// @pre ポーズ評価より前に呼ぶ。
void ProcessRootMotion(Scene& scene,
                       AnimatorComponent& animator,
                       GameObject& owner,
                       const std::vector<WeightedClip>& clips,
                       float dt,
                       std::uint64_t frameCount)
{
    const RootMotionDelta delta = AccumulateRootMotion(animator, clips, frameCount);
    PruneRootMotionSamples(animator, frameCount);
    ApplyRootMotionResult(scene, animator, owner, delta, dt);
    DispatchAnimatorMove(owner, animator);
}

void ClearRootMotionDelta(AnimatorComponent& animator)
{
    animator.rootMotionDeltaPosition = math::Vector3::ZERO;
    animator.rootMotionDeltaRotation = math::Quaternion::Identity();
    animator.rootMotionWorldDelta = math::Vector3::ZERO;
    animator.rootMotionWorldVelocity = math::Vector3::ZERO;
    animator.rootMotionDeltaTime = 0.0f;
    animator.rootMotionAppliedByEngine = false;
}

} // namespace animator_system_detail
} // namespace fbzz::scene
