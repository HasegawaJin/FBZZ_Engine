/// @file    AnimatorLayers.cpp
/// @brief   追加レイヤーのクリップ蓄積・マスク・加算姿勢の適用。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp から役割ごとに分けた。関数の中身と呼び出し順は変えていない。
#include "AnimatorSystemInternal.hpp"
#include <algorithm>
#include <string>
#include <vector>
#include "AnimationClipHelpers.hpp"
#include "AnimatorBoneHierarchy.hpp"
#include "AnimatorTrackApplication.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Asset/Animation/Clips/AnimationSampling.hpp>
#include <Math/Scalar/MathUtils.hpp>

namespace fbzz::scene {

using animation_clip_detail::FindClipBySource;
using animator_detail::ApplyPropertyTracks;
using animator_detail::FindAnimationTarget;
using animator_detail::FindAnimationTargetByNodeName;
using animator_detail::PublishSkeletonPose;
using animator_detail::SetRootBoneLocalInAnimationSpace;
using asset::SampleVectorKeys;
using asset::SampleQuaternionKeys;


namespace animator_system_detail {

namespace {

/// @brief このレイヤーが対象ボーンへ効く割合 0..1。
/// @return マスク未指定なら 1、指定したのに未ロードなら 0。
/// @note 未ロードで 1 に落とすと、上半身用レイヤーが全身を上書きして原因が見えなくなる。
float LayerBoneWeight(const AnimationLayer& layer,
                             const std::string& path,
                             const std::string& nodeName)
{
    if (layer.mask.loaded) {
        return asset::EvaluateAvatarMaskWeight(layer.mask.asset, path, nodeName);
    }
    if (!layer.mask.path.empty()) {
        return 0.0f;
    }

    (void)path;
    (void)nodeName;
    return 1.0f;
}

/// @brief 加算レイヤーの基準クリップを解決する。
/// @return 未設定・未解決なら nullptr (呼び出し側は加算クリップ自身の先頭キーを基準にする)。
const asset::AnimationClip* ResolveAdditiveReferenceClip(
    const AnimatorComponent& animator, const AnimationLayer& layer)
{
    if (layer.additiveReference.sourcePath.empty() &&
        layer.additiveReference.clipName.empty()) {
        return nullptr;
    }
    if (const auto* clip = FindClipBySource(animator,
            layer.additiveReference.sourcePath, layer.additiveReference.clipName)) {
        return clip;
    }
    if (!layer.additiveReference.clipName.empty()) {
        return FindClipByName(animator, layer.additiveReference.clipName);
    }
    return nullptr;
}

/// @brief 対象ボーンの加算基準 TRS を取り出す。
/// @param[in] referenceClip nullptr または該当トラック無しなら track 自身の先頭キーを使う。
/// @param[in] referenceTime 基準クリップ上の時刻 [s]。
void ResolveAdditiveReferencePose(const asset::AnimationClip* referenceClip,
                                         float referenceTime,
                                         const asset::NodeAnimationTrack& track,
                                         math::Vector3& outPosition,
                                         math::Quaternion& outRotation,
                                         math::Vector3& outScale)
{
    if (referenceClip) {
        const double tps = referenceClip->ticksPerSecond > 0.0
            ? referenceClip->ticksPerSecond : 30.0;
        const double ticks = static_cast<double>(referenceTime) * tps;
        for (const auto& refTrack : referenceClip->tracks) {
            const bool sameTarget =
                (!track.targetPath.empty() && refTrack.targetPath == track.targetPath) ||
                (!track.nodeName.empty()   && refTrack.nodeName   == track.nodeName);
            if (!sameTarget) {
                continue;
            }
            outPosition = SampleVectorKeys(
                refTrack.positions, ticks, math::Vector3::ZERO, refTrack.interp);
            outRotation = SampleQuaternionKeys(
                refTrack.rotations, ticks, math::Quaternion::Identity(), refTrack.interp);
            outScale = SampleVectorKeys(
                refTrack.scales, ticks, math::Vector3::ONE, refTrack.interp);
            return;
        }
    }
    outPosition = track.positions.empty() ? math::Vector3::ZERO : track.positions.front().value;
    outRotation = track.rotations.empty() ? math::Quaternion::Identity() : track.rotations.front().value;
    outScale    = track.scales.empty()    ? math::Vector3::ONE : track.scales.front().value;
}

/// @brief Slot (ワンショット差し込み) の再生位置とフェードを進める。末尾に達したら自動でフェードアウトする。
/// @note 専用ステートと復帰遷移を足さずに「上半身へ割り込ませて終わったら戻る」を成立させる。
/// @note slot.driven の間は外部 (SequenceSystem) が時刻とフェードを書くので触らない。
/// @return 再生中のクリップ。非アクティブ・未解決・フェードアウト完了なら nullptr (未解決はその場で畳む)。
const asset::AnimationClip* UpdateLayerSlot(
    AnimatorComponent& animator, AnimationLayer& layer, float dt)
{
    AnimationSlotPlayback& slot = layer.slot;
    if (!slot.active) {
        slot.weight = 0.0f;
        return nullptr;
    }

    const asset::AnimationClip* clip =
        FindClipBySource(animator, slot.sourcePath, slot.clipName);
    if (!clip && !slot.clipName.empty()) {
        clip = FindClipByName(animator, slot.clipName);
    }
    if (!clip) {
        slot.active = false;
        slot.weight = 0.0f;
        return nullptr;
    }

    if (slot.driven) {
        return clip;
    }

    const float duration = static_cast<float>(clip->GetDurationSeconds());
    if (animator.playing) {
        slot.time += dt * slot.speed * animator.speed;
        if (slot.loop && duration > 0.0f) {
            slot.time = WrapTime(slot.time, duration);
        } else if (duration > 0.0f) {
            slot.time = std::clamp(slot.time, 0.0f, duration);
            const float fadeOutStart = (std::max)(duration - slot.fadeOutDuration, 0.0f);
            if (slot.time >= fadeOutStart) {
                slot.stopping = true;
            }
        }
    }

    const float fadeDuration = slot.stopping ? slot.fadeOutDuration : slot.fadeInDuration;
    const float step = fadeDuration > math::EPSILON ? dt / fadeDuration : 1.0f;
    slot.weight += slot.stopping ? -step : step;
    slot.weight = std::clamp(slot.weight, 0.0f, 1.0f);

    if (slot.stopping && slot.weight <= math::EPSILON) {
        slot.active = false;
        slot.weight = 0.0f;
        return nullptr;
    }
    return clip;
}

/// @brief レイヤー内で 1 ボーンぶんのポーズを積む作業バッファ。
/// @note 累積 weight に対する比率で積み、順序に依存しない加重平均にする (単純な順次 Lerp は後ろほど強く出る)。
struct LayerBonePose {
    GameObject*      target       = nullptr;
    math::Vector3    position     = math::Vector3::ZERO;
    math::Quaternion rotation     = math::Quaternion::Identity();
    math::Vector3    scale        = math::Vector3::ZERO;
    math::Vector3    deltaPosition= math::Vector3::ZERO;
    math::Quaternion deltaRotation= math::Quaternion::Identity();
    math::Vector3    deltaScale   = math::Vector3::ZERO;
    float            accumWeight  = 0.0f;
    bool             hasRotation  = false;
    float            boneWeight   = 0.0f; ///< 積むたびに max で更新する。
};

/// @brief 1 レイヤーぶんのクリップ集合を評価し、ボーンごとのポーズを poses へ積む。
/// @param[in] clipSetWeight クリップ集合全体に掛ける係数 (Slot に押しのけられる割合)。
void AccumulateLayerClips(AnimatorComponent& animator,
                                 AnimationLayer& layer,
                                 const asset::Skeleton& skeleton,
                                 GameObject& owner,
                                 SkinnedMeshRenderer& smr,
                                 const std::vector<WeightedClip>& clips,
                                 float clipSetWeight,
                                 const asset::AnimationClip* additiveReferenceClip,
                                 std::vector<LayerBonePose>& poses)
{
    if (clipSetWeight <= math::EPSILON) {
        return;
    }

    for (const auto& weighted : clips) {
        if (!weighted.clip || weighted.weight <= math::EPSILON) {
            continue;
        }
        const float clipWeight = weighted.weight * clipSetWeight;

        for (const auto& track : weighted.clip->tracks) {
            std::string targetPath = track.targetPath;
            std::string targetName = track.nodeName;
            const RetargetBoneMapping* retarget = nullptr;
            for (const auto& mapping : layer.retargetMappings) {
                if (mapping.sourcePath == targetPath || mapping.sourcePath == targetName) {
                    retarget = &mapping;
                    targetPath = mapping.targetPath;
                    const size_t slash = targetPath.find_last_of('/');
                    targetName = slash == std::string::npos
                        ? targetPath : targetPath.substr(slash + 1);
                    break;
                }
            }

            // 旧クリップは targetPath が空、または古い階層を指すので名前へフォールバックする。
            GameObject* target = targetPath.empty()
                ? nullptr : FindAnimationTarget(owner, targetPath);
            if (!target && !targetName.empty()) {
                target = FindAnimationTargetByNodeName(owner, targetName);
            }
            if (!target) {
                continue;
            }

            const BoneComponent* bone = target->GetComponent<BoneComponent>();
            if (!bone) {
                continue;
            }

            std::string maskPath = targetPath;
            if (bone->nodeIndex >= 0) {
                maskPath = asset::BuildSkeletonNodePath(skeleton, bone->nodeIndex);
            }
            if (maskPath.empty()) {
                maskPath = bone->boneName;
            }
            const std::string maskName = bone->boneName.empty() ? targetName : bone->boneName;
            const float boneWeight = LayerBoneWeight(layer, maskPath, maskName);
            if (boneWeight <= math::EPSILON) {
                continue;
            }

            math::Vector3 sampledPosition = SampleVectorKeys(
                track.positions, weighted.ticks, target->transform.position, track.interp);
            math::Quaternion sampledRotation = SampleQuaternionKeys(
                track.rotations, weighted.ticks, target->transform.rotation, track.interp);
            math::Vector3 sampledScale = SampleVectorKeys(
                track.scales, weighted.ticks, target->transform.scale, track.interp);
            if (retarget) {
                sampledPosition = sampledPosition * retarget->translationScale;
                sampledRotation = (retarget->rotationOffset * sampledRotation).Normalized();
            }

            // 線形探索で足りる (レイヤー内のクリップは多くて数本)。
            LayerBonePose* pose = nullptr;
            for (auto& p : poses)
                if (p.target == target) {
                    pose = &p;
                    break;
                }
            if (!pose) {
                poses.push_back(LayerBonePose{});
                pose = &poses.back();
                pose->target = target;
            }
            // retarget でボーンパスが変わると値が揺れるので、積む順序に依存しない最大値を採る。
            pose->boneWeight = (std::max)(pose->boneWeight, boneWeight);

            if (layer.mode == AnimationLayerMode::Override) {
                const float total = pose->accumWeight + clipWeight;
                const float t = total > math::EPSILON ? clipWeight / total : 0.0f;
                pose->position = math::Vector3::Lerp(pose->position, sampledPosition, t);
                pose->scale    = math::Vector3::Lerp(pose->scale, sampledScale, t);
                if (!pose->hasRotation) {
                    pose->rotation = sampledRotation;
                    pose->hasRotation = true;
                } else {
                    pose->rotation =
                        math::Quaternion::Slerp(pose->rotation, sampledRotation, t).Normalized();
                }
                pose->accumWeight = total;
            } else {
                math::Vector3    refPosition;
                math::Quaternion refRotation;
                math::Vector3    refScale;
                ResolveAdditiveReferencePose(
                    additiveReferenceClip, layer.additiveReference.time, track,
                    refPosition, refRotation, refScale);

                pose->deltaPosition += (sampledPosition - refPosition) * clipWeight;
                pose->deltaScale    += (sampledScale - refScale) * clipWeight;
                const math::Quaternion rotationDelta =
                    refRotation.Inverse() * sampledRotation;
                pose->deltaRotation = (pose->deltaRotation * math::Quaternion::Slerp(
                    math::Quaternion::Identity(), rotationDelta, clipWeight)).Normalized();
                pose->accumWeight += clipWeight;
                pose->hasRotation = true;
            }
        }
        ApplyPropertyTracks(owner, *weighted.clip, weighted.ticks, &smr);
    }
}

/// @brief レイヤーのステートマシンを進め、評価対象クリップを返す。
/// @return クロスフェード中は遷移元 (1-w) と遷移先 (w) を混ぜたリスト。
std::vector<WeightedClip> BuildLayerStateClips(
    AnimatorComponent& animator, AnimationLayer& layer, float dt)
{
    std::vector<WeightedClip> result;

    if (layer.states.empty()) {
        return result;
    }

    StateMachineScope scope = LayerScope(layer);
    InitStateMachineScoped(scope);
    UpdateBlendTreeDampingIn(animator, layer.states, dt);
    UpdateStateMachineScoped(animator, scope, dt);

    if (auto* currentState = FindState(layer.states, scope.currentStateName)) {
        AdvanceBlendTreePhase(animator, *currentState, scope.stateTime, dt);
    }
    if (!scope.blendToState.empty()) {
        if (auto* nextState = FindState(layer.states, scope.blendToState)) {
            AdvanceBlendTreePhase(animator, *nextState, scope.blendToTime, dt);
        }
    }

    const AnimationState* curSt = FindState(layer.states, scope.currentStateName);
    if (!curSt) {
        return result;
    }

    result = BuildStateClips(animator, *curSt, scope.stateTime);
    if (scope.blendToState.empty()) {
        return result;
    }

    const float w = std::clamp(scope.blendWeight, 0.0f, 1.0f);
    for (auto& clip : result) {
        clip.weight *= (1.0f - w);
    }
    if (const AnimationState* nextSt = FindState(layer.states, scope.blendToState)) {
        for (auto clip : BuildStateClips(animator, *nextSt, scope.blendToTime)) {
            clip.weight *= w;
            result.push_back(clip);
        }
    }
    return result;
}

} // namespace

/// @brief Base Layer の全身ポーズの上へ、追加レイヤーをボーン単位の weight で Override / Additive 合成する。
/// @pre RunStateMachineAnimatorPath の後に呼ぶ。
void ApplyAnimationLayers(AnimatorComponent& animator,
                          const asset::Skeleton& skeleton,
                          Scene& scene,
                          GameObject& owner,
                          SkinnedMeshRenderer& smr,
                          float dt)
{
    if (skeleton.rootNodeIndex < 0 ||
        skeleton.rootNodeIndex >= static_cast<int>(skeleton.nodes.size()) ||
        smr.nodeEntities.size() < skeleton.nodes.size() ||
        animator.nodeGlobalTransforms.size() < skeleton.nodes.size()) {
        return;
    }
    if (animator.layers.empty()) {
        return;
    }

    // Base Layer の伝播で root local へ焼いた rootInverse を先に外す。外さないと再伝播で二重に積まれる。
    if (GameObject* rootBone =
            scene.GetGameObject(smr.nodeEntities[static_cast<size_t>(skeleton.rootNodeIndex)])) {
        SetRootBoneLocalInAnimationSpace(*rootBone, skeleton.rootInverseTransform);
    }

    bool poseChanged = false;
    std::vector<LayerBonePose> poses;

    for (auto& layer : animator.layers) {
        if (!layer.enabled) {
            continue;
        }
        // 追加直後の空レイヤーでマスク読み込み等の副作用を起こさない。
        if (layer.states.empty() && !layer.slot.active) {
            continue;
        }
        SyncAvatarMask(layer.mask);

        // Slot とステートマシンはレイヤー weight 0 でも進める。黙らせている間も時間は流れ、復帰時に途中から鳴る。
        const asset::AnimationClip* slotClip = UpdateLayerSlot(animator, layer, dt);
        const float slotWeight = slotClip ? layer.slot.weight : 0.0f;

        auto stateClips = BuildLayerStateClips(animator, layer, dt);
        if (layer.weight <= math::EPSILON) {
            continue;
        }
        if (stateClips.empty() && !slotClip) {
            continue;
        }

        const asset::AnimationClip* additiveReference =
            layer.mode == AnimationLayerMode::Additive
                ? ResolveAdditiveReferenceClip(animator, layer)
                : nullptr;

        poses.clear();
        AccumulateLayerClips(animator, layer, skeleton, owner, smr, stateClips,
                             1.0f - slotWeight, additiveReference, poses);

        if (slotClip && slotWeight > math::EPSILON) {
            const double tps = slotClip->ticksPerSecond > 0.0 ? slotClip->ticksPerSecond : 30.0;
            std::vector<WeightedClip> slotClips;
            // Slot も Base と同じルートモーション設定で抜く。Base だけ抜くと Slot が乗った瞬間にルートごと飛ぶ。
            slotClips.push_back(WeightedClip{
                slotClip, nullptr, static_cast<double>(layer.slot.time) * tps, 1.0f, 1.0f,
                ResolveRootMotion(animator, *slotClip), animator.speed < 0.0f });
            AccumulateLayerClips(animator, layer, skeleton, owner, smr, slotClips,
                                 slotWeight, additiveReference, poses);
        }

        for (const auto& pose : poses) {
            if (!pose.target || pose.accumWeight <= math::EPSILON) {
                continue;
            }
            // Override は補間係数なので 1 で頭打ち。Additive は差分の倍率なので MAX_LAYER_WEIGHT まで許す (Slerp は t > 1 を外挿する)。
            const float rawAlpha = layer.weight * pose.boneWeight;
            const float alpha = layer.mode == AnimationLayerMode::Override
                ? std::clamp(rawAlpha, 0.0f, 1.0f)
                : std::clamp(rawAlpha, 0.0f, MAX_LAYER_WEIGHT);
            if (alpha <= math::EPSILON) {
                continue;
            }

            if (layer.mode == AnimationLayerMode::Override) {
                pose.target->transform.position = math::Vector3::Lerp(
                    pose.target->transform.position, pose.position, alpha);
                if (pose.hasRotation) {
                    pose.target->transform.rotation = math::Quaternion::Slerp(
                        pose.target->transform.rotation, pose.rotation, alpha).Normalized();
                }
                pose.target->transform.scale = math::Vector3::Lerp(
                    pose.target->transform.scale, pose.scale, alpha);
            } else {
                pose.target->transform.position += pose.deltaPosition * alpha;
                pose.target->transform.rotation =
                    (pose.target->transform.rotation * math::Quaternion::Slerp(
                        math::Quaternion::Identity(), pose.deltaRotation, alpha)).Normalized();
                pose.target->transform.scale += pose.deltaScale * alpha;
            }
            poseChanged = true;
        }
    }

    if (poseChanged || !animator.layers.empty()) {
        PublishSkeletonPose(scene, owner, skeleton, smr, animator);
    }
}

} // namespace animator_system_detail
} // namespace fbzz::scene
