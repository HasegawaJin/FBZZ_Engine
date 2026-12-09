/// @file    AnimatorSystem.cpp
/// @brief   スケルタルアニメーションのサンプリングとスキニングパレットのアップロード。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#include <Engine/Scene/Systems/Animation/AnimatorSystem.hpp>
#include "AnimationClipHelpers.hpp"
#include "AnimatorBoneHierarchy.hpp"
#include "AnimatorTrackApplication.hpp"
#include "AnimatorSystemInternal.hpp"
#include "BoneBakePrepared.hpp"
#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Systems/Transform/TransformSystem.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Gameplay/TargetPointComponent.hpp>
#include <Engine/Scene/ControlPoints/PresentationControlPoints.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <bit>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <numeric>
#include <span>
#include <Core/Profiler/ProfileScope.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::scene {

using animation_clip_detail::FindClipBySource;
using animator_detail::ApplyBindPoseToBones;
using animator_detail::ApplyPropertyTracks;
using animator_detail::ApplyTransformTracks;
using animator_detail::DispatchAnimationEvents;
using animator_detail::SyncBoneHierarchy;
using animator_detail::FindAnimationTarget;
using animator_detail::FindAnimationTargetByNodeName;
using animator_detail::PropagateNonBoneChildTransforms;
using animator_detail::PublishSkeletonPose;
using animator_detail::SetRootBoneLocalInAnimationSpace;
using animator_detail::UpdateWorldTransform;
using animator_system_detail::SkinningCB;
using animator_system_detail::ResolveRootMotion;
using animator_system_detail::UpdateMorphVertexBuffers;
using animator_system_detail::UpdateSkinnedBounds;
using animator_system_detail::UploadBindPose;
using animator_system_detail::SnapshotPreviousBonePalette;
using animator_system_detail::FindState;
using animator_system_detail::WeightedClip;
using animator_system_detail::BuildStateClips;
using animator_system_detail::GetStateDuration;
using animator_system_detail::BlendedLocalPoseWorkspace;
using animator_system_detail::EvaluateNBlendedNodeRecursive;
using animator_system_detail::ApplyNBlendedPoseToBones;
using animator_system_detail::InitStateMachine;
using animator_system_detail::UpdateBlendTreeDamping;
using animator_system_detail::AdvanceBlendTreePhase;
using animator_system_detail::UpdateStateMachine;
using animator_system_detail::AppendBlendedClips;
using animator_system_detail::TryInterruptPoseBlend;
using animator_system_detail::ProcessRootMotion;
using animator_system_detail::SyncAvatarMask;
using animator_system_detail::ApplyAnimationLayers;
using animator_system_detail::ClearRootMotionDelta;
using animator_system_detail::RefreshAnimatorAssets;

/// @brief 現在ステートで最も weight が大きいクリップ。イベント・プロパティトラックの対象になる。
static const asset::AnimationClip* ResolveStateMachineEffectClip(AnimatorComponent& animator)
{
    const AnimationState* state = FindState(animator.states, animator.currentStateName);
    if (!state) {
        return nullptr;
    }
    auto clips = BuildStateClips(animator, *state, animator.stateTime);
    const auto best = std::max_element(clips.begin(), clips.end(),
        [](const WeightedClip& a, const WeightedClip& b) { return a.weight < b.weight; });
    return best != clips.end() ? best->clip : nullptr;
}

/// @brief スケルトンを持たない Animator のステートマシンを 1 フレーム進める。
/// @return イベント・トラック適用の対象クリップ。無ければ nullptr。
static const asset::AnimationClip* AdvanceStateMachineAnimator(AnimatorComponent& animator, float dt)
{
    InitStateMachine(animator);
    UpdateBlendTreeDamping(animator, dt);
    UpdateStateMachine(animator, dt);
    if (auto* state = FindState(animator.states, animator.currentStateName)) {
        AdvanceBlendTreePhase(animator, *state, animator.stateTime, dt);
    }
    return ResolveStateMachineEffectClip(animator);
}

/// @brief クリップのプロパティトラックとイベントを適用する。
/// @param[in,out] smr モーフトラックが指定したウェイトだけを更新する。null ならモーフ適用を省く。
/// @param[in] applyTransformTracks スケルトン経路では false。ブレンド済み Bone を単独クリップで上書きすると手と武器が別軌道になる。
/// @param[in] frameCount 現在のフレーム番号 (SystemContext::frameCount)。イベント記録に刻む。
static void ApplyClipSideEffects(GameObject& owner,
                                  AnimatorComponent& animator,
                                  const asset::AnimationClip& clip,
                                  SkinnedMeshRenderer* smr,
                                  float previousTime,
                                  float currentTime,
                                  bool applyTransformTracks,
                                  std::uint64_t frameCount)
{
    const double ticksPerSecond = clip.ticksPerSecond > 0.0 ? clip.ticksPerSecond : 30.0;
    const double ticks = static_cast<double>(currentTime) * ticksPerSecond;
    if (applyTransformTracks) {
        FBZZ_PROFILE_SCOPE("AnimatorSystem::ApplyTransformTracks");
        ApplyTransformTracks(owner, clip, ticks);
    }
    {
        FBZZ_PROFILE_SCOPE("AnimatorSystem::ApplyPropertyTracks");
        ApplyPropertyTracks(owner, clip, ticks, smr);
    }
    const bool reverse = animator.speed < 0.0f;
    const bool looped = reverse ? currentTime > previousTime : currentTime < previousTime;
    // イベントの区間判定は同じクリップを続けて再生していることが前提。
    if (animator.previousEventClipName == clip.name) {
        DispatchAnimationEvents(owner, animator, clip, previousTime, currentTime, looped, reverse, frameCount);
    }
    animator.previousEventTime = currentTime;
    animator.previousEventClipName = clip.name;
}

/// @brief ベースレイヤーの位相分散が可能な姿勢評価か調べる。
/// @param[in] animator アニメーションの設定とロード済みクリップ。
/// @param[in] owner Animator を持つオブジェクト。リグ構成とアクティブ状態を参照する。
/// @param[in] renderer モーフの設定を確認するスキンドメッシュ。
/// @param[in] safeLod ビューとシーンの条件で姿勢 LOD を許可できるか。
/// @param[in] interval 姿勢の評価間隔 [s]。
static bool PhaseEligible(const AnimatorComponent& animator, GameObject& owner, const SkinnedMeshRenderer& renderer,
    bool safeLod, float interval)
{
    // 位相分散を有効にできる場合に限り、評価間隔が対象範囲か確認する。
    const bool validPoseLod = safeLod && animator.poseLodEnabled && std::isfinite(interval)
        && interval > math::EPSILON && interval <= 1.0f;
    if (!validPoseLod) {
        return false;
    }

    // ベースレイヤー以外の入力やルートモーションがある場合は、通常の評価経路に戻す。
    const bool usesOnlyLegacyBasePose = animator.boneBakeMode == static_cast<int>(BoneBakeMode::LEGACY)
        && !animator.boneBake.active && animator.baseLayerMask.path.empty() && animator.layers.empty()
        && !animator.externalPose && !animator.rootMotion.Extracts();
    if (!usesOnlyLegacyBasePose) {
        return false;
    }

    // リロードや状態遷移が進行中の姿勢は再利用の対象にしない。
    const bool currentClipInputs = animator.clipsLoaded && animator.ClipCount() != 0
        && animator.appliedAssetGeneration == asset::AssetManager::GetAssetGeneration()
        && animator.loadedControllerPath == animator.controllerPath && animator.blendToState.empty();
    if (!currentClipInputs) {
        return false;
    }
    if (!owner.activeInHierarchy() || !animator.enabled || !renderer.morphWeights.empty()) {
        return false;
    }

    // 後段で姿勢を補正するリグと、毎回の評価に依存するクリップは対象外とする。
    const bool usesProceduralPose = owner.GetComponent<IKSolverComponent>() || owner.GetComponent<SpringBoneComponent>()
        || owner.GetComponent<RagdollComponent>() || owner.GetComponent<MotionWarpComponent>();
    if (usesProceduralPose || !FindState(animator.states, animator.currentStateName)) {
        return false;
    }
    for (const auto& clip : animator.Clips()) {
        if (clip.hasRootMotion || !clip.events.empty() || !clip.propertyTracks.empty()) {
            return false;
        }
    }
    return true;
}
static bool PhaseHierarchyEligible(Scene& scene,const asset::Skeleton& skeleton,const SkinnedMeshRenderer& smr)
{
    if(skeleton.rootNodeIndex<0 || static_cast<size_t>(skeleton.rootNodeIndex)>=skeleton.nodes.size()
        || smr.nodeEntities.size()!=skeleton.nodes.size() || skeleton.bones.empty()) {
        return false;
    }
    for(EntityID id:smr.nodeEntities) {
        auto* object=scene.GetGameObject(id);
        if(!object || object->GetComponent<IKSolverComponent>() || object->GetComponent<SpringBoneComponent>() || object->GetComponent<RagdollComponent>()
            || object->GetComponent<MotionWarpComponent>()) {
            return false;
        }
    }
    for(size_t bone=0;bone<(std::min)(skeleton.bones.size(),size_t{asset::MAX_SKINNING_BONES});++bone)
        if(skeleton.bones[bone].nodeIndex<0 || static_cast<size_t>(skeleton.bones[bone].nodeIndex)>=skeleton.nodes.size()) {
            return false;
        }
    return true;
}
/// @note バインド・ベイク・静止姿勢の早期終了では到達せず、稼働中の階層と有効なボーンがすべてそろったことを確認する。
static bool SuccessfulPhaseLegacyPose(Scene& scene,const asset::Skeleton& skeleton,const SkinnedMeshRenderer& smr,
                                     const AnimatorComponent& animator,const std::vector<uint8_t>& evaluated,
                                     const std::vector<uint8_t>& propagated)
{
    const size_t bones=(std::min)(skeleton.bones.size(),size_t{asset::MAX_SKINNING_BONES});
    if(!bones || animator.boneMatrices.size()!=bones || animator.nodeGlobalTransforms.size()!=skeleton.nodes.size()
        || smr.nodeEntities.size()<skeleton.nodes.size() || evaluated.size()!=skeleton.nodes.size()
        || propagated.size()!=skeleton.nodes.size()) {
        return false;
    }
    for(size_t node=0;node<skeleton.nodes.size();++node) {
        auto* object=scene.GetGameObject(smr.nodeEntities[node]);
        if(!object || !evaluated[node] || !propagated[node] || object->GetComponent<IKSolverComponent>()
            || object->GetComponent<SpringBoneComponent>() || object->GetComponent<RagdollComponent>() || object->GetComponent<MotionWarpComponent>()) {
            return false;
        }
    }
    for(size_t bone=0;bone<bones;++bone)
        if(skeleton.bones[bone].nodeIndex<0 || static_cast<size_t>(skeleton.bones[bone].nodeIndex)>=skeleton.nodes.size()) {
            return false;
        }
    return true;
}
struct PhaseRun {
    animation_phase_detail::Ticket ticket;
    animation_phase_detail::RefreshOutcome outcome;
    bool creditDue=false;
};
static animation_phase_detail::Key PhaseKey(Scene& scene,EntityID id)
{
    return {scene.GetComponentLifetime<AnimatorComponent>(id),id.index,id.generation};
}
static animation_phase_detail::Source PhaseSource(Scene& scene,renderer::ResourceManager& resources,
                                                const AnimatorComponent& animator,const SkinnedMeshRenderer& renderer,EntityID rendererID,std::uint64_t frameCount)
{
    animation_phase_detail::Source source{resources.Lifetime().FrameStamp(),frameCount,scene.GetRenderSceneGeneration(),resources.GetInstanceId(),resources.Lifetime().CurrentEpoch().GetGeneration()};
    source.assetGeneration=static_cast<uint64_t>(asset::AssetManager::GetAssetGeneration());
    source.rendererLifetime=scene.GetComponentLifetime<SkinnedMeshRenderer>(rendererID);
    source.rendererIndex = rendererID.index;
    source.rendererGeneration = rendererID.generation;
    // 生存中のレンダラーから読んだ識別値は診断専用であり、ポインターへの復元や寿命判定には使わない。
    source.modelIdentity=static_cast<uint64_t>(std::bit_cast<uintptr_t>(renderer.model));
    source.skeletonIdentity=renderer.model?static_cast<uint64_t>(std::bit_cast<uintptr_t>(renderer.model->skeleton.get())):0;
    const float config[]={animator.poseLodNearDistance,animator.poseLodFarDistance,animator.poseLodMidInterval,
        animator.poseLodFarInterval,animator.localTimeScale,animator.speed};
    for(size_t index=0;index<source.lodSettings.size();++index) {
        std::memcpy(&source.lodSettings[index],&config[index],sizeof(float));
    }
    return source;
}
static SkinnedMeshRenderer* LivePhaseRenderer(GameObject& owner,EntityID& rendererID)
{
    if (auto* renderer = owner.GetComponent<SkinnedMeshRenderer>()) {
        rendererID = owner.GetID();
        return renderer;
    }
    for(int child=0;child<owner.GetChildCount();++child)
        if (auto* object = owner.GetChild(child)) {
            if (auto* renderer = object->GetComponent<SkinnedMeshRenderer>()) {
                rendererID = object->GetID();
                return renderer;
            }
        }
    return nullptr;
}

static void RunStateMachineAnimatorPath(AnimatorComponent& animator,
                                        const asset::Skeleton& skeleton,
                                        Scene& scene,
                                        GameObject& go,
                                        SkinnedMeshRenderer& smr,
                                        renderer::ResourceManager& resources,
                                        float dt, std::uint64_t frameCount, bool evaluatePose, bool allowBoneBake,
                                        BoneBakeFallback bakeFallback, bool lodGatePassed, bool reducedInterval,
                                        animation_phase_detail::RefreshOutcome* phaseOutcome=nullptr)
{
    {
    AnimationWorkScope stateWork(AnimationWorkPart::STATE_MACHINE);
    InitStateMachine(animator);
    auto& snapshot = animator.interruptedPose;
    if (animator.blendToState.empty() || snapshot.skeleton != &skeleton ||
        snapshot.nodes.size() != skeleton.nodes.size()) {
        snapshot.nodes.clear();
    }
    const bool interrupted = TryInterruptPoseBlend(animator, skeleton);
    UpdateBlendTreeDamping(animator, dt);
    if (!interrupted) {
        UpdateStateMachine(animator, dt);
    }
    if (animator.blendToState.empty()) {
        snapshot.nodes.clear();
    }
    if (auto* currentState = FindState(animator.states, animator.currentStateName)) {
        AdvanceBlendTreePhase(animator, *currentState, animator.stateTime, dt);
    }
    if (!animator.blendToState.empty()) {
        if (auto* nextState = FindState(animator.states, animator.blendToState)) {
            AdvanceBlendTreePhase(animator, *nextState, animator.blendToTime, dt);
        }
    }

    }

    // ベイク LOD は CPU パレット、GPU 再生、境界で同じ公開結果を保持し、検証時にサンプルを進めない。
    bool holdBakedPose = false;
    if (!evaluatePose && lodGatePassed && reducedInterval && allowBoneBake && animator.boneBake.active
        && animator.poseStateName == animator.currentStateName && animator.blendToState.empty()) {
        AnimationWorkScope clipWork(AnimationWorkPart::CLIP_SELECTION);
        if (const auto* state = FindState(animator.states, animator.currentStateName)) {
            const auto clips = BuildStateClips(animator, *state, animator.stateTime);
            std::array<BoneBakeClipInput, 2> inputs{};
            size_t count = 0;
            bool supported = true;
            for (const auto& weighted : clips) {
                if (weighted.rootMotion.HasTrack()) {
                    supported = false;
                    break;
                }
                if (!weighted.clip || weighted.weight <= math::EPSILON) {
                    continue;
                }
                if (count == inputs.size()) {
                    supported = false;
                    break;
                }
                inputs[count++] = {weighted.clip, weighted.ticks, weighted.weight};
            }
            holdBakedPose = supported && CanHoldBoneBake(animator, *smr.model,
                std::span<const BoneBakeClipInput>(inputs.data(), count));
        }
    }
    // 遷移やベイク条件の喪失時は即時更新し、姿勢を保持する間は対応する境界と GPU 出力も保持する。
    // モード 3 の安定した CPU フォールバックでは通常の距離 LOD を使い、ベイク終了時や履歴喪失時は即時更新する。
    const bool forceBakeRefresh = animator.boneBake.active
        || (animator.boneBakeMode != static_cast<int>(BoneBakeMode::LEGACY)
            && animator.boneBakeMode != static_cast<int>(BoneBakeMode::GPU_POSE_SHARED))
        || (animator.boneBakeMode == static_cast<int>(BoneBakeMode::GPU_POSE_SHARED) && !animator.prevBoneMatricesValid);
    animator.poseEvaluatedThisFrame = evaluatePose || animator.poseStateName != animator.currentStateName
        || !animator.blendToState.empty() || (!holdBakedPose && forceBakeRefresh);
    if(auto* observation=CurrentAnimationActorRow()) {
        observation->actualDecisionAvailable = true;
        observation->actualRefresh = animator.poseEvaluatedThisFrame;
        observation->forceReasonsAvailable=true;
        observation->forceReasons=(animator.poseStateName!=animator.currentStateName?animation_actor_detail::STATE_CHANGED:0u)
            |(!animator.blendToState.empty()?animation_actor_detail::BLENDING:0u)
            |(!holdBakedPose && animator.boneBakeMode!=static_cast<int>(BoneBakeMode::LEGACY)?animation_actor_detail::NON_LEGACY_MODE:0u)
            |(!holdBakedPose && animator.boneBake.active?animation_actor_detail::BAKED_ACTIVE:0u);
    }
    if (auto* row = CurrentAnimationWorkRow()) {
        row->CountPoseDecision({
            .lodGatePassed = lodGatePassed,
            .reducedInterval = reducedInterval,
            .refreshEntered = animator.poseEvaluatedThisFrame});
    }
    if(phaseOutcome) {
        phaseOutcome->refreshEntered=animator.poseEvaluatedThisFrame;
    }
    if (!animator.poseEvaluatedThisFrame) {
        return;
    }
    animator.boneBake.active = false;
    animator.boneBake.fallback = bakeFallback;
    animator.poseStateName = animator.currentStateName;
    animator.poseUpdateElapsed = 0.0f;
    ++animator.poseEvaluationCount;

    const AnimationState* curSt = FindState(animator.states, animator.currentStateName);
    animator.currentBlendWeights.clear();
    animator.currentBlendDuration = 0.0f;

    // 後段の Layer / IK が読むので、配列とボーン階層は早期 return より前に必ず用意する。
    const size_t boneCount = (std::min)(skeleton.bones.size(),
                                        static_cast<size_t>(asset::MAX_SKINNING_BONES));
    const bool retainGpuSeed = allowBoneBake && animator.boneBakeMode == static_cast<int>(BoneBakeMode::GPU_POSE_SHARED)
        && animator.boneBake.gpuReady && animator.boneMatrices.size() == boneCount
        && animator.nodeGlobalTransforms.size() == skeleton.nodes.size();
    if (!retainGpuSeed) {
        animator.boneMatrices.assign(boneCount, math::Matrix4::Identity());
        animator.nodeGlobalTransforms.assign(skeleton.nodes.size(), math::Matrix4::Identity());
    }
    if (skeleton.rootNodeIndex < 0 ||
        skeleton.rootNodeIndex >= static_cast<int>(skeleton.nodes.size())) {
        UploadBindPose(animator, resources, &skeleton);
        ProcessRootMotion(scene, animator, go, {}, dt, frameCount);
        return;
    }
    bool hierarchyReady = false;
    const auto syncHierarchy = [&]() {
        // 既存のバインドでは数値と名前だけを更新し、ノードが欠けていればコールバックが発生し得る生成経路を使う。
        if (smr.nodeEntities.size() != skeleton.nodes.size() || !std::all_of(smr.nodeEntities.begin(), smr.nodeEntities.end(),
            [&scene](EntityID entity) { return scene.GetGameObject(entity) != nullptr; })) {
            BoneCbBatch::BeforeBoneHierarchy(resources);
        }
        if (!hierarchyReady) {
            hierarchyReady = SyncBoneHierarchy(scene,go,smr,skeleton);
        }
        return hierarchyReady;
    };
    if ((!allowBoneBake || animator.rootMotion.Extracts()) && !syncHierarchy()) {
        UploadBindPose(animator, resources, &skeleton);
        ProcessRootMotion(scene, animator, go, {}, dt, frameCount);
        return;
    }

    // externalPose は Script が骨のローカルを直接書く構成。バインド姿勢へ戻さず、今の骨からパレットを組む。
    // パレットを埋めるのは Animator だけなので、Animator を外す運用ではメッシュが動かない。
    const auto applyRestPose = [&]() {
        if (!syncHierarchy()) {
            UploadBindPose(animator, resources, &skeleton);
            return;
        }
        if (animator.externalPose) {
            PublishSkeletonPose(scene, go, skeleton, smr, animator);
            return;
        }
        ApplyBindPoseToBones(scene, skeleton, smr, go);
        UploadBindPose(animator, resources, &skeleton);
    };

    // 評価できるクリップが無くても移動量ゼロを公開する。前フレームの delta が残ると ExtractOnly の Script が動き続ける。
    if (!curSt) {
        applyRestPose();
        ProcessRootMotion(scene, animator, go, {}, dt, frameCount);
        return;
    }

    std::vector<WeightedClip> currentClips;
    const auto& snapshot = animator.interruptedPose;
    const bool hasSnapshot = !snapshot.nodes.empty();
    const float targetWeight = std::clamp(animator.blendWeight, 0.0f, 1.0f);
    {
        AnimationWorkScope clipWork(AnimationWorkPart::CLIP_SELECTION);
        const auto* sampleState = hasSnapshot ? FindState(animator.states, animator.blendToState) : curSt;
        if (sampleState) {
            currentClips = BuildStateClips(animator, *sampleState,
                hasSnapshot ? animator.blendToTime : animator.stateTime);
        }
    }
    if (currentClips.empty()) {
        applyRestPose();
        ProcessRootMotion(scene, animator, go, {}, dt, frameCount);
        return;
    }

    animator.currentBlendDuration = GetStateDuration(animator, *curSt);
    bool exposeBlendWeights = hasSnapshot || curSt->mode != AnimationStateMode::Clip;

    if (!hasSnapshot && !animator.blendToState.empty()) {
        const AnimationState* nextSt = FindState(animator.states, animator.blendToState);
        exposeBlendWeights = true;
        auto nextClips = nextSt
            ? BuildStateClips(animator, *nextSt, animator.blendToTime)
            : std::vector<WeightedClip>{};

        if (!nextClips.empty()) {
            AppendBlendedClips(currentClips, nextClips, targetWeight);
        } else {
            // 遷移先クリップが無ければ遷移を打ち切り、現クリップ単独で続ける。
            animator.blendToState.clear();
            animator.blendWeight = 0.0f;
        }
    }

    // 最終姿勢への実寄与率を公開する。遷移元と遷移先で同じクリップを使う場合は合算する。
    if (exposeBlendWeights) {
        if (hasSnapshot) {
            for (const auto& [name, weight] : snapshot.clipWeights) {
                const float contribution = weight * (1.0f - targetWeight);
                if (contribution > math::EPSILON) {
                    animator.currentBlendWeights.emplace_back(name, contribution);
                }
            }
        }
        for (const auto& weighted : currentClips) {
            const float contribution = weighted.weight * (hasSnapshot ? targetWeight : 1.0f);
            if (!weighted.clip || contribution <= math::EPSILON) {
                continue;
            }
            const std::string& name =
                weighted.motion && !weighted.motion->clipName.empty()
                ? weighted.motion->clipName
                : weighted.clip->name;
            const auto existing = std::find_if(
                animator.currentBlendWeights.begin(),
                animator.currentBlendWeights.end(),
                [&name](const auto& entry) { return entry.first == name; });
            if (existing != animator.currentBlendWeights.end()) {
                existing->second += contribution;
            }
            else {
                animator.currentBlendWeights.emplace_back(name, contribution);
            }
        }
    }

    animator.currentIKWeight = 0.0f;
    for (const auto& weighted : currentClips) {
        animator.currentIKWeight += weighted.ikWeight * weighted.weight;
    }
    if (hasSnapshot) {
        animator.currentIKWeight = std::lerp(snapshot.ikWeight, animator.currentIKWeight, targetWeight);
    }
    animator.currentIKWeight = std::clamp(animator.currentIKWeight, 0.0f, 1.0f);

    // 遷移中は currentClips に遷移元・遷移先が weight 付きで入るので、移動量も姿勢と同じ比率で混ざる。
    // ルートモーションを使うクリップがあれば、先に階層を同期して処理する。
    const bool rootControl = std::any_of(currentClips.begin(), currentClips.end(), [](const auto& weighted) { return weighted.rootMotion.HasTrack(); });
    if (rootControl && !syncHierarchy()) {
        UploadBindPose(animator, resources, &skeleton);
        ProcessRootMotion(scene, animator, go, {}, dt, frameCount);
        return;
    }
    ProcessRootMotion(scene, animator, go, currentClips, dt, frameCount);

    if (allowBoneBake && hasSnapshot) {
        animator.boneBake.fallback = BoneBakeFallback::INVALID_SOURCE;
    }
    if (allowBoneBake && !hasSnapshot) {
        std::vector<BoneBakeClipInput> bakeClips;
        bakeClips.reserve(currentClips.size());
        for (const auto& weighted : currentClips) {
            if (weighted.clip && weighted.weight > math::EPSILON) {
                bakeClips.push_back({weighted.clip, weighted.ticks, weighted.weight});
            }
        }
        if (rootControl) {
            animator.boneBake.fallback = BoneBakeFallback::ROOT_MOTION;
        }
        else if (TryEvaluateBoneBake(animator, *smr.model, bakeClips)) {
            if (auto* row = CurrentAnimationWorkRow()) {
                ++row->poseBakedSuccesses;
            }
            return;
        }
    }

    // 階層を同期してから、ローカルポーズのワークスペースを用意する。
    if (!syncHierarchy()) {
        UploadBindPose(animator, resources, &skeleton);
        ProcessRootMotion(scene, animator, go, {}, dt, frameCount);
        return;
    }
    BlendedLocalPoseWorkspace localPoses(skeleton, currentClips, snapshot.nodes, targetWeight);
    auto& evaluationVisited = localPoses.EvaluationVisited();
    {
    // クリップをブレンドしてノードのポーズを評価する。
    AnimationWorkScope fkWork(AnimationWorkPart::LEGACY_FK);
    EvaluateNBlendedNodeRecursive(
        skeleton, currentClips, skeleton.rootNodeIndex,
        math::Matrix4::Identity(),
        animator.boneMatrices, animator.nodeGlobalTransforms, evaluationVisited, localPoses, CurrentAnimationWorkRow());
    if (auto* row = CurrentAnimationWorkRow()) {
        ++row->poseLegacyFkCalls;
    }
    }
    // ベースレイヤーのマスクを読み込み、ボーンへ適用する。
    const auto& mask = animator.baseLayerMask;
    const bool maskNeedsLoad = !mask.path.empty() &&
        !((mask.loaded || mask.failed) && mask.loadedPath == mask.path);
    SyncAvatarMask(animator.baseLayerMask);
    // 初回・差替 IO のログ sink などが mutable clip を変えた場合も、従来どおり Bone 適用で再サンプルする。
    if (maskNeedsLoad) {
        localPoses.Invalidate();
    }
    {
    // ブレンドしたポーズをボーンへ書き込み、スケルトンのポーズを公開する。
    AnimationWorkScope applyWork(AnimationWorkPart::BONE_APPLICATION);
    ApplyNBlendedPoseToBones(scene, skeleton, currentClips, smr,
                             animator.baseLayerMask.loaded ? &animator.baseLayerMask.asset : nullptr,
                             localPoses);
    }

    AnimationWorkScope propagationWork(AnimationWorkPart::PROPAGATION_REBUILD);
    auto& propagationVisited = localPoses.PropagationVisited();
    PublishSkeletonPose(scene, go, skeleton, smr, animator, propagationVisited);
    if(phaseOutcome && phaseOutcome->verifySuccess) {
        phaseOutcome->successfulLegacy=SuccessfulPhaseLegacyPose(scene,skeleton,smr,animator,evaluationVisited,propagationVisited);
    }
}

/// @note Transform と SkinnedMeshRenderer も書くと宣言する。漏らすと LODSystem 等と同じ並列バッチに入り競合する。
ComponentAccess AnimatorSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<AnimatorComponent, TargetPointComponent, CameraComponent, IKSolverComponent, SpringBoneComponent, RagdollComponent, MotionWarpComponent>()
        .Writes<AnimatorComponent, BoneComponent, SkinnedMeshRenderer, Transform>();
}

OrderingHints AnimatorSystem::GetOrder() const
{
    return OrderingHints{}.After<TransformLateUpdate>();
}

namespace {

/// @note Pause は物理補正済みの姿勢を保持し、前回パレットと移動差分だけを静止状態へ揃える。
void HoldPausedPose(AnimatorComponent& animator, renderer::ResourceManager& resources, std::uint64_t frameCount)
{
    animator.poseEvaluatedThisFrame = false;
    animator.firedEvents.clear();
    SnapshotPreviousBonePalette(animator, resources);
    ClearRootMotionDelta(animator);
    // 再開直後の差分を失わないよう、連続した有効履歴だけ時計を止めたまま描画フレームへ繋ぐ。
    if (animator.clipsLoaded && animator.appliedAssetGeneration == asset::AssetManager::GetAssetGeneration()
        && animator.loadedControllerPath == animator.controllerPath) {
        for (auto& sample : animator.rootMotionSamples)
            if (sample.frame + 1 == frameCount) {
                sample.frame = frameCount;
            }
    }
}

/// @note 編集中もソケットの親付けとボーン選択に階層が要るため、バインド姿勢で構築する。
void PublishStoppedPose(Scene& scene, GameObject& go, AnimatorComponent& animator,
                        SkinnedMeshRenderer* smr, const asset::Skeleton* skeleton,
                        renderer::ResourceManager& resources)
{
    animator.boneBake = {};
    if (smr && skeleton && skeleton->rootNodeIndex >= 0 &&
        skeleton->rootNodeIndex < static_cast<int>(skeleton->nodes.size()))
    {
        if (SyncBoneHierarchy(scene, go, *smr, *skeleton)) {
            ApplyBindPoseToBones(scene, *skeleton, *smr, go);
        }
    }
    UploadBindPose(animator, resources, skeleton);
    // 停止中は移動量ゼロを公開する。前フレームの delta が残ると Inspector やポーリングが古い値を掴む。
    ClearRootMotionDelta(animator);
    animator.rootMotionSamples.clear();
}

/// @note 骨がなくてもステートを進め、Root Motion・イベント・プロパティの副作用を適用する。
void AdvanceWithoutSkeleton(Scene& scene, GameObject& go, AnimatorComponent& animator,
                            SkinnedMeshRenderer* smr, renderer::ResourceManager& resources,
                            float previousTime, float dt, std::uint64_t frameCount)
{
    animator.boneBake = {};
    const asset::AnimationClip* clip = AdvanceStateMachineAnimator(animator, dt);
    if (clip) {
        const float currentTime = animator.stateTime;
        const double tps = clip->ticksPerSecond > 0.0 ? clip->ticksPerSecond : 30.0;
        ProcessRootMotion(scene, animator, go,
            { WeightedClip{ clip, nullptr,
                            static_cast<double>(currentTime) * tps, 1.0f, 1.0f,
                            ResolveRootMotion(animator, *clip),
                            animator.speed < 0.0f } },
            dt, frameCount);
        ApplyClipSideEffects(go, animator, *clip, smr,
                             previousTime, currentTime, true, frameCount);
        if (smr) {
            UpdateMorphVertexBuffers(*smr, resources);
        }
    }
    UploadBindPose(animator, resources);
}

float FindNearestCameraDistanceSquared(const std::vector<math::Vector3>& cameraPositions,
                                       const math::Vector3& worldPosition)
{
    float nearestSquared = (std::numeric_limits<float>::max)();
    for (const auto& position : cameraPositions) {
        nearestSquared = (std::min)(nearestSquared, (position - worldPosition).LengthSq());
    }
    return nearestSquared;
}

bool HasRigControl(GameObject& object)
{
    return object.GetComponent<IKSolverComponent>() || object.GetComponent<SpringBoneComponent>()
        || object.GetComponent<RagdollComponent>() || object.GetComponent<MotionWarpComponent>();
}

BoneBakeFallback ResolveBoneBakeFallback(Scene& scene, GameObject& go,
                                         const AnimatorComponent& animator, const SkinnedMeshRenderer& smr,
                                         const std::vector<math::Vector3>& cameraPositions)
{
    const int mode = animator.boneBakeMode;
    if (mode != static_cast<int>(BoneBakeMode::CPU_BAKED) && mode != static_cast<int>(BoneBakeMode::GPU_SHARED)
        && mode != static_cast<int>(BoneBakeMode::GPU_POSE_SHARED)) {
        return BoneBakeFallback::DISABLED;
    }
    if (animator.boneBakeRequireCpuBones) {
        return BoneBakeFallback::CPU_BONES_REQUIRED;
    }
    if (animator.externalPose || HasRigControl(go)) {
        return BoneBakeFallback::RIG_CONTROL;
    }
    if (!animator.layers.empty() || !animator.baseLayerMask.path.empty()) {
        return BoneBakeFallback::LAYERS_OR_MASK;
    }
    if (!smr.morphWeights.empty()) {
        return BoneBakeFallback::MORPH;
    }
    if (!std::isfinite(animator.boneBakeMinDistance) || animator.boneBakeMinDistance < 0.0f) {
        return BoneBakeFallback::INVALID_SOURCE;
    }

    const float nearestSquared = FindNearestCameraDistanceSquared(cameraPositions, go.transform.worldPosition);
    const float minimumDistance = animator.boneBakeMinDistance;
    BoneBakeFallback fallback = cameraPositions.empty() || nearestSquared < minimumDistance * minimumDistance
        ? BoneBakeFallback::NEAR_CAMERA : BoneBakeFallback::NONE;

    // 先に評価した Actor のコールバックで制御が追加され得る。共有を決定するたびに現在のボーンを確認する。
    if (!scene.GetEntities<IKSolverComponent>().empty() || !scene.GetEntities<SpringBoneComponent>().empty()
        || !scene.GetEntities<RagdollComponent>().empty() || !scene.GetEntities<MotionWarpComponent>().empty()) {
        for (EntityID node : smr.nodeEntities) {
            auto* boneObject = scene.GetGameObject(node);
            if (boneObject && HasRigControl(*boneObject)) {
                fallback = BoneBakeFallback::RIG_CONTROL;
            }
        }
    }
    return fallback;
}

}

void AnimatorSystem::Update(SystemContext& ctx)
{
    FBZZ_PROFILE_SCOPE("AnimatorSystem");
    if (!ctx.resources) {
        return;
    }
    Scene& scene = ctx.scene;
    renderer::ResourceManager& resources = *ctx.resources;
    // Actor 一覧を固定 → 前回姿勢を保存 → 今回の姿勢を評価 → 副作用と境界を更新 → 描画用パレットを送る。
    const bool phaseEnabled = ctx.simulating
        && BeginAnimationPhaseDistribution(resources.Lifetime().FrameStamp(), ctx.frameCount, scene.GetRenderSceneGeneration());
    AnimationActorFrame actorFrame(ctx.simulating,resources.Lifetime().FrameStamp(),scene.GetRenderSceneGeneration(),resources.Lifetime().CurrentEpoch().GetGeneration(),resources.GetInstanceId(),ctx.frameCount,ctx.deltaTime,ctx.unscaledDeltaTime);
    AnimationWorkFrame workFrame(ctx.simulating,resources.Lifetime().FrameStamp(),scene.GetRenderSceneGeneration(),resources.Lifetime().CurrentEpoch().GetGeneration());
    // 互換バッチの送信後に最終的な入力情報を読み、新しい時計や所有権は追加しない。
    struct ObservationSourceEnd {
        AnimationWorkFrame& frame;
        AnimationActorFrame& actors;
        renderer::ResourceManager& resources;
        Scene& scene;
        bool active;
        ~ObservationSourceEnd()
        {
            if (active) {
                frame.FinalizeSource(resources.Lifetime().FrameStamp(), scene.GetRenderSceneGeneration(), resources.Lifetime().CurrentEpoch().GetGeneration());
            }
            if (actors.Active()) {
                actors.FinalizeSource(scene,resources.Lifetime().FrameStamp(),scene.GetRenderSceneGeneration(),resources.Lifetime().CurrentEpoch().GetGeneration(),resources.GetInstanceId());
            }
        }
    } observationSourceEnd{workFrame, actorFrame, resources, scene, CurrentAnimationWorkRow() != nullptr};
    AnimationWorkScope independentTotal(AnimationWorkPart::TOTAL);
    std::vector<math::Vector3> cameraPositions;
    for (EntityID cameraId : scene.GetEntities<CameraComponent>()) {
        const auto* camera = scene.GetComponent<CameraComponent>(cameraId);
        const auto* owner = scene.GetGameObject(cameraId);
        if (camera && camera->enabled && owner && owner->activeInHierarchy()) {
            cameraPositions.push_back(owner->transform.worldPosition);
        }
    }
    // コールバックはコンポーネントを追加・削除できるため、走査の元に使う EntityID だけをコピーする。
    const auto animatorSpan = scene.GetEntities<AnimatorComponent>();
    const auto animatorEntities = std::vector<EntityID>(
        animatorSpan.begin(),
        animatorSpan.end());

    if(actorFrame.Active()) {
        actorFrame.SetPopulation(animatorEntities.size());
    }
    const bool requestedBatch = AnimationCompatibilityBatchRequested();
    const bool automaticBatch = ctx.simulating && !phaseEnabled && !actorFrame.Active() && resources.Buffers().DefersResourceUpdates();
    BoneCbBatch compatibilityBatch(resources,ctx.simulating && (requestedBatch || automaticBatch),animatorEntities.size());
    for (EntityID id : animatorEntities) {
        GameObject* gameObject = scene.GetGameObject(id);
        if (!gameObject || !gameObject->activeInHierarchy()) {
            if(actorFrame.Active()) {
                actorFrame.CountExcluded(gameObject?1u:0u);
            }
            if(phaseEnabled) {
                CancelAnimationPhaseDistribution(PhaseKey(scene,id));
            }
            continue;
        }
        GameObject& go = *gameObject;

        // 対象の Animator を取り、バッチ評価に載せられるかを判定する。
        auto* animator = go.GetComponent<AnimatorComponent>();
        // Animator が無い、または無効なら、除外として数えて次へ進む。
        if (!animator || !animator->enabled) {
            if(actorFrame.Active()) {
                actorFrame.CountExcluded(animator?3u:2u);
            }
            if(phaseEnabled) {
                CancelAnimationPhaseDistribution(PhaseKey(scene,id));
            }
            continue;
        }
        // 一時停止中は、前の姿勢を保って次へ進む。
        if (!ctx.simulating && ctx.playing) {
            if (AnimationPhaseDistributionEnabled()) {
                CancelAnimationPhaseDistribution(PhaseKey(scene, id));
            }
            HoldPausedPose(*animator, resources, ctx.frameCount);
            continue;
        }
        // このアクターの観測を始める。ボーンベイクのフォールバックが変わったら、ログへ出す。
        auto* actorObservation=actorFrame.Active()?actorFrame.BeginActor(id.index,id.generation,
            scene.GetComponentLifetime<AnimatorComponent>(id),ctx.dt,animator->localTimeScale):nullptr;
        AnimationActorScope actorScope(actorObservation);
        if (animator->boneBake.fallback != animator->boneBake.reportedFallback) {
            BoneCbBatch::BeforeBoneHierarchy(resources);
            FBZZ_LOG_DEBUG("BoneBake '%s': %s (source status=%d)", go.name.c_str(),
                BoneBakeFallbackName(animator->boneBake.fallback), static_cast<int>(animator->boneBake.bakeStatus));
            animator->boneBake.reportedFallback = animator->boneBake.fallback;
        }
        // レイヤー・マスク・ルートモーション・イベントなどが無ければ、バッチ評価に載せられる。
        bool canBatch = animator->boneBakeMode != static_cast<int>(BoneBakeMode::LEGACY)
            && !animator->boneBakeRequireCpuBones && !animator->externalPose && animator->layers.empty()
            && animator->baseLayerMask.path.empty() && animator->clipsLoaded
            && animator->appliedAssetGeneration == asset::AssetManager::GetAssetGeneration()
            && animator->loadedControllerPath == animator->controllerPath
            && !animator->rootMotion.Extracts() && animator->rootMotion.source == RootMotionSource::ClipDefined;
        for (const auto& clip : animator->Clips()) {
            canBatch &= !clip.hasRootMotion && clip.events.empty() && clip.propertyTracks.empty();
        }
        for (const auto& state : animator->states) {
            canBatch &= state.mode == AnimationStateMode::Clip;
        }
        // GPU の姿勢が準備でき、他の IK 系システムが無ければ、自動バッチの対象にする。
        EntityID batchRendererId = EntityID::INVALID;
        const auto* batchRenderer = automaticBatch ? LivePhaseRenderer(go, batchRendererId) : nullptr;
        const bool preparedActor = automaticBatch && animator->skinningBuffer.IsValid() && animator->prevSkinningBuffer.IsValid()
            && animator->boneBake.gpuReady && animator->boneBake.gpuOwner == resources.GetInstanceId()
            && animator->boneBake.gpuEpoch.IsCurrent(resources)
            && scene.GetEntities<IKSolverComponent>().empty() && scene.GetEntities<SpringBoneComponent>().empty()
            && scene.GetEntities<RagdollComponent>().empty()
            && scene.GetEntities<MotionWarpComponent>().empty() && batchRenderer && batchRenderer->model
            && batchRenderer->skinnedBufferModel == batchRenderer->model
            && batchRenderer->morphWeights == batchRenderer->appliedMorphWeights
            && batchRenderer->morphVertexBuffers.size() == batchRenderer->model->meshes.size()
            && AreBoneBakeAssetsPrepared(*animator, *batchRenderer->model);
        // バッチの対象かを記録し、このフレームの時間の進みを決める。
        compatibilityBatch.SetActorEligible(canBatch && ((requestedBatch && animator->boneBake.active) || preparedActor));
        const float dt = ctx.dt * std::clamp(animator->localTimeScale, 0.0f, 8.0f);
        // このフレームのイベントと姿勢の評価状態を初期化する。
        animator->firedEvents.clear();
        // 姿勢を保持する間は、次の姿勢またはバインド姿勢へ切り替えるまで対応するカリング境界を使う。
        animator->poseEvaluatedThisFrame = false;

        RefreshAnimatorAssets(*animator);

        if (!animator->skinningBuffer.IsValid()) {
            animator->skinningBuffer = resources.Buffers().CreateConstant(sizeof(SkinningCB));
        }
        if (!animator->prevSkinningBuffer.IsValid()) {
            animator->prevSkinningBuffer = resources.Buffers().CreateConstant(sizeof(SkinningCB));
        }

        // 上書き直前の boneMatrices が、IKSystem / SpringBoneSystem の補正込みの前フレーム確定ポーズ。
        SnapshotPreviousBonePalette(*animator, resources);
        if (animator->boneBake.invalidateHistory) {
            if(actorObservation) {
                actorObservation->previousHistoryInvalidatedAfterSnapshot=true;
            }
            animator->prevBoneMatricesValid = false;
            animator->boneBake.invalidateHistory = false;
        }

        // SkinnedMeshRenderer が自身に無ければ直下の子から探す (submesh 分割階層)。
        // SkinnedMeshRenderer のモデルを読み込み、スケルトンを確かめる。
        auto* smr = go.GetComponent<SkinnedMeshRenderer>();
        if (!smr) {
            for (int ci = 0, cn = go.GetChildCount(); ci < cn; ++ci) {
                if (auto* child = go.GetChild(ci)) {
                    if (auto* s = child->GetComponent<SkinnedMeshRenderer>()) {
                        smr = s;
                        break;
                    }
                }
            }
        }
        if (smr && !smr->model && !smr->modelPath.empty()) {
            smr->model = asset::AssetManager::LoadAndGet<asset::Model>(smr->modelPath);
        }

        const asset::Skeleton* skeleton = nullptr;
        if (smr && smr->model && smr->model->skeleton) {
            skeleton = smr->model->skeleton.get();
        }
        if (skeleton && smr->model) {
            AnimationWorkScope preparationWork(AnimationWorkPart::BAKE_PREPARATION);
            PrepareBoneBakeAssets(*animator, *smr->model);
        }
        if (auto* row = CurrentAnimationWorkRow()) {
            ++row->animators;
            if (skeleton) {
                row->boneMatrices += skeleton->bones.size();
            }
        }

        // AutoDetect のトラック解決は Skeleton を持たない BuildStateClips からも呼ばれるので、ルート名を焼いておく。
        animator->skeletonRootNodeName.clear();
        if (skeleton && skeleton->rootNodeIndex >= 0 &&
            static_cast<size_t>(skeleton->rootNodeIndex) < skeleton->nodes.size()) {
            animator->skeletonRootNodeName =
                skeleton->nodes[static_cast<size_t>(skeleton->rootNodeIndex)].name;
        }

        // 再生は Play Mode のみ。停止中はバインドポーズで静止させる (モーション確認は Animation Preview の役目)。
        if (!ctx.simulating) {
            if (AnimationPhaseDistributionEnabled()) {
                CancelAnimationPhaseDistribution(PhaseKey(scene, id));
            }
            PublishStoppedPose(scene, go, *animator, smr, skeleton, resources);
            continue;
        }

        // 状態機械を進めて、再生時間と状態の遷移を更新する。
        const float previousTime = animator->stateTime;
        if(actorObservation && !skeleton) {
            actorObservation->posePathStatus=2;
        }
        if (!skeleton) {
            if(phaseEnabled) {
                CancelAnimationPhaseDistribution(PhaseKey(scene,id));
            }
            AdvanceWithoutSkeleton(scene, go, *animator, smr, resources, previousTime, dt, ctx.frameCount);
            if(actorObservation) {
                actorFrame.FinishActor(actorObservation,scene,resources.Lifetime().FrameStamp(),scene.GetRenderSceneGeneration(),resources.Lifetime().CurrentEpoch().GetGeneration(),resources.GetInstanceId());
            }
            continue;
        }

        // LOD が飛ばせるのは姿勢評価だけ。ルートモーションや補正が必要な Actor は毎回評価する。
        // 姿勢の LOD (評価の間引き) を決め、このフレームで姿勢を評価するかを判定する。
        // クリップがプロパティトラックを持たず、LOD に安全な条件が揃っているかを調べる。
        float interval = 0.0f;
        const AnimationState* lodState = FindState(animator->states, animator->currentStateName);
        bool poseOnlyClips = animator->ClipCount() != 0;
        if (animator->poseLodEnabled)
            for (const auto& clip : animator->Clips()) {
                poseOnlyClips &= clip.propertyTracks.empty();
            }
        const bool safeLod = animator->poseLodEnabled && lodState && poseOnlyClips
            && animator->blendToState.empty() && !animator->externalPose
            && !animator->rootMotion.Extracts() && animator->layers.empty()
            && !HasRigControl(go) && !cameraPositions.empty();
        // 最も近いカメラとの距離から、評価の間隔を近・中・遠の 3 段階で決める。
        if (safeLod) {
            const float nearestSq = FindNearestCameraDistanceSquared(cameraPositions, go.transform.worldPosition);
            const float nearDistance = (std::max)(0.0f, animator->poseLodNearDistance);
            const float farDistance = (std::max)(nearDistance, animator->poseLodFarDistance);
            if(actorObservation) {
                actorObservation->lodBandAvailable = true;
                actorObservation->nearestCameraDistanceSquared = nearestSq;
                actorObservation->selectedLodBand=nearestSq>farDistance*farDistance?2u:(nearestSq>nearDistance*nearDistance?1u:0u);
            }
            if (nearestSq > farDistance * farDistance) {
                interval = animator->poseLodFarInterval;
            } else if (nearestSq > nearDistance * nearDistance) {
                interval = animator->poseLodMidInterval;
            }
            if (!std::isfinite(interval)) {
                interval = 0.0f;
            }
            interval = std::clamp(interval, 0.0f, 1.0f);
        }
        // LOD の判断を観測へ記録する。
        if(actorObservation) {
            actorObservation->posePathStatus = 1;
            actorObservation->lodDecisionAvailable = true;
            actorObservation->safeLod = safeLod;
            actorObservation->effectiveInterval = interval;
            actorObservation->elapsedBeforeAdd = animator->poseUpdateElapsed;
        }
        // 経過時間を足して、今フレームで姿勢を評価するかを決める。
        animator->poseUpdateElapsed += (std::max)(0.0f, ctx.dt);
        const bool evaluatePose = interval == 0.0f || animator->poseSkeleton != skeleton || animator->boneMatrices.empty()
            || animator->poseUpdateElapsed + math::EPSILON >= interval;
        // 評価する理由を、ビットの組として観測へ記録する。
        if(actorObservation) {
            actorObservation->elapsedAtDecision = animator->poseUpdateElapsed;
            actorObservation->dueArgument = evaluatePose;
            actorObservation->dueReasons=(interval==0.0f?animation_actor_detail::ZERO_INTERVAL:0u)
                |(animator->poseSkeleton!=skeleton?animation_actor_detail::SKELETON_CHANGED:0u)
                |(animator->boneMatrices.empty()?animation_actor_detail::EMPTY_PALETTE:0u)
                |(animator->poseUpdateElapsed+math::EPSILON>=interval?animation_actor_detail::ELAPSED_THRESHOLD:0u);
        }

        // 姿勢を評価する。ボーンベイクが使えるなら先に試し、使えなければ通常のクリップ評価に戻す。
        std::optional<PhaseRun> phaseRun;
        if(phaseEnabled) {
            phaseRun.emplace();
            EntityID rendererID = EntityID::INVALID;
            auto* liveRenderer = LivePhaseRenderer(go, rendererID);
            if(liveRenderer)phaseRun->ticket=PrepareAnimationPhaseDistribution(PhaseKey(scene,id),
                PhaseSource(scene,resources,*animator,*liveRenderer,rendererID,ctx.frameCount),interval,
                PhaseEligible(*animator,go,*liveRenderer,safeLod,interval));
            else {
                CancelAnimationPhaseDistribution(PhaseKey(scene,id));
            }
            if(phaseRun->ticket.credit>0 && (!liveRenderer || !liveRenderer->model || !liveRenderer->model->skeleton
                || !PhaseHierarchyEligible(scene,*liveRenderer->model->skeleton,*liveRenderer))) {
                CancelAnimationPhaseDistribution(phaseRun->ticket.key);
                phaseRun->ticket.credit = 0;
            }
            phaseRun->outcome.verifySuccess=phaseRun->ticket.canSeed;
            phaseRun->creditDue=animation_phase_detail::CreditDue(evaluatePose,animator->poseUpdateElapsed,interval,phaseRun->ticket.credit);
            if(phaseRun->creditDue) {
                CountAnimationPhaseCreditDue();
            }
        }

        const BoneBakeFallback bakeFallback = ResolveBoneBakeFallback(scene, go, *animator, *smr, cameraPositions);
        const bool allowBoneBake = bakeFallback == BoneBakeFallback::NONE;
        // 診断の基準値はスカラーだけであり、既存のスケジューリングと姿勢評価の判断に反映しない。
        auto* observation = CurrentAnimationWorkRow();
        const uint64_t bindCallsBefore = observation ? observation->bindPaletteUpdateCalls : 0;
        const uint64_t fkCallsBefore = observation ? observation->poseLegacyFkCalls : 0;
        const uint64_t bakedSuccessesBefore = observation ? observation->poseBakedSuccesses : 0;
        RunStateMachineAnimatorPath(*animator, *skeleton, scene, go, *smr, resources, dt, ctx.frameCount,
            evaluatePose || (phaseRun && phaseRun->creditDue), allowBoneBake,
            bakeFallback, safeLod, interval > 0.0f, phaseRun?&phaseRun->outcome:nullptr);
        if (observation && animator->poseEvaluatedThisFrame) {
            const bool bindFallback = observation->bindPaletteUpdateCalls != bindCallsBefore;
            if (bindFallback) {
                ++observation->poseBindFallbackActors;
            }
            if (!bindFallback && observation->poseLegacyFkCalls == fkCallsBefore && observation->poseBakedSuccesses == bakedSuccessesBefore) {
                ++observation->poseOtherRefreshActors;
            }
        }
        if (!animator->boneBake.active) {
            animator->boneBake.cpuDeferred = false;
        }
        if (animator->boneBake.previousCpuDeferred && !animator->boneBake.cpuDeferred) {
            const auto lifetime = scene.GetComponentLifetime<AnimatorComponent>(id);
            const auto generation = scene.GetRenderSceneGeneration();
            const auto assetGeneration = asset::AssetManager::GetAssetGeneration();
            const auto owner = resources.GetInstanceId();
            const auto epoch = resources.Lifetime().CurrentEpoch();
            BoneCbBatch::BeforeBoneHierarchy(resources);
            MaterializeBoneBakeCpu(*animator, resources, false);
            // ネイティブ更新中に編集が走り得るため、以前のコンポーネントやスケルトンを通して姿勢を反映しない。
            if (scene.GetRenderSceneGeneration() != generation || scene.GetGameObject(id) != &go
                || scene.GetComponent<AnimatorComponent>(id) != animator || scene.GetComponentLifetime<AnimatorComponent>(id) != lifetime
                || asset::AssetManager::GetAssetGeneration() != assetGeneration || resources.GetInstanceId() != owner
                || !epoch.IsCurrent(resources)) {
                continue;
            }
        }
        animator->poseSkeleton = skeleton;

        // 追加レイヤーとクリップの副作用を適用してから、最終姿勢に合う描画境界を更新する。
        {
            AnimationWorkScope effectWork(AnimationWorkPart::SIDE_EFFECTS_BOUNDS);
            ApplyAnimationLayers(*animator, *skeleton, scene, go, *smr, dt);

            const asset::AnimationClip* effectClip = ResolveStateMachineEffectClip(*animator);
            if (effectClip) {
                const float currentTime = animator->stateTime;
                ApplyClipSideEffects(go, *animator, *effectClip, smr,
                                     previousTime, currentTime, false, ctx.frameCount);
            }
            UpdateMorphVertexBuffers(*smr, resources);
            if (animator->poseEvaluatedThisFrame) {
                UpdateSkinnedBounds(*animator, *skeleton);
            }
        }
        if (auto* row = CurrentAnimationWorkRow()) {
            if (!animator->boneBake.active) {
                ++row->legacyPoses;
            } else if (animator->boneBakeMode >= static_cast<int>(BoneBakeMode::GPU_SHARED)) {
                ++row->bakedGpuPoses;
            } else {
                ++row->bakedCpuPoses;
            }
        }
        if(actorObservation) {
            actorFrame.FinishActor(actorObservation,scene,resources.Lifetime().FrameStamp(),scene.GetRenderSceneGeneration(),resources.Lifetime().CurrentEpoch().GetGeneration(),resources.GetInstanceId());
        }

        if(phaseRun) {
            // 姿勢・演出のコールバック後に再取得できるよう、記録にはスカラーの識別値だけを保持する。
            const auto key=PhaseKey(scene,id);
            const auto* live = scene.GetComponent<AnimatorComponent>(id);
            auto* owner = scene.GetGameObject(id);
            EntityID rendererID = EntityID::INVALID;
            auto* liveRenderer = owner ? LivePhaseRenderer(*owner, rendererID) : nullptr;
            const bool coherent=key==phaseRun->ticket.key && live && owner && liveRenderer
                && PhaseSource(scene,resources,*live,*liveRenderer,rendererID,ctx.frameCount)==phaseRun->ticket.source
                && PhaseEligible(*live,*owner,*liveRenderer,safeLod,interval)
                && (!phaseRun->outcome.successfulLegacy || (liveRenderer->model && liveRenderer->model->skeleton
                    && PhaseHierarchyEligible(scene,*liveRenderer->model->skeleton,*liveRenderer)));
            CompleteAnimationPhaseDistribution(phaseRun->ticket,phaseRun->outcome,coherent);
        }

        // 保持した姿勢の再転送を省き、GPU で確定する姿勢はその経路に転送を任せる。
        if (!animator->poseEvaluatedThisFrame || animator->boneBake.cpuDeferred) {
            continue;
        }

        {
            AnimationWorkScope currentCbWork(AnimationWorkPart::CURRENT_CB);
            if (auto* row = CurrentAnimationWorkRow()) {
                ++row->currentPaletteUpdateCalls;
                row->currentPaletteApiBytes += asset::MAX_SKINNING_BONES * sizeof(math::Matrix4);
            }
            BoneCbBatch::UpdatePalette(resources, animator->skinningBuffer, animator->boneMatrices);
        }
    }
}

}
