/// @file    AnimatorSystem.cpp
/// @brief   スケルタルアニメーションのサンプリングとスキニングパレットのアップロード。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#include <Engine/Scene/Systems/Animation/AnimatorSystem.hpp>
#include "AnimationClipHelpers.hpp"
#include "AnimatorBoneHierarchy.hpp"
#include "AnimatorTrackApplication.hpp"
#include "AnimatorSystemInternal.hpp"
#include "BonePoseHelpers.hpp"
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

namespace {

/// @note クリップの副作用を適用する対象。
struct ClipSideEffectTarget {
    GameObject& owner;                ///< Animator を持つオブジェクト。
    AnimatorComponent& animator;      ///< イベント履歴の書き込み先。
    SkinnedMeshRenderer* smr;         ///< モーフトラックの書き込み先。null ならモーフ適用を省く。
    std::uint64_t frameCount;         ///< 現在のフレーム番号 (SystemContext::frameCount)。イベント記録に刻む。
};

}

/// @brief クリップのプロパティトラックとイベントを適用する。
/// @param[in] applyTransformTracks スケルトン経路では false。ブレンド済み Bone を単独クリップで上書きすると手と武器が別軌道になる。
static void ApplyClipSideEffects(const ClipSideEffectTarget& target,
                                 const asset::AnimationClip& clip,
                                 float previousTime,
                                 float currentTime,
                                 bool applyTransformTracks)
{
    AnimatorComponent& animator = target.animator;
    const double ticksPerSecond = clip.ticksPerSecond > 0.0 ? clip.ticksPerSecond : 30.0;
    const double ticks = static_cast<double>(currentTime) * ticksPerSecond;
    if (applyTransformTracks) {
        FBZZ_PROFILE_SCOPE("AnimatorSystem::ApplyTransformTracks");
        ApplyTransformTracks(target.owner, clip, ticks);
    }
    {
        FBZZ_PROFILE_SCOPE("AnimatorSystem::ApplyPropertyTracks");
        ApplyPropertyTracks(target.owner, clip, ticks, target.smr);
    }
    const bool reverse = animator.speed < 0.0f;
    const bool looped = reverse ? currentTime > previousTime : currentTime < previousTime;
    // イベントの区間判定は同じクリップを続けて再生していることが前提。
    if (animator.previousEventClipName == clip.name) {
        DispatchAnimationEvents(target.owner, animator, clip,
            { previousTime, currentTime, looped, reverse }, target.frameCount);
    }
    animator.previousEventTime = currentTime;
    animator.previousEventClipName = clip.name;
}

/// @note リグ制御 (IK・揺れもの・ラグドール・モーションワープ) が付いているか。付いた姿勢は共有・間引きの対象外にする。
static bool HasRigControl(GameObject& object)
{
    return object.GetComponent<IKSolverComponent>() || object.GetComponent<SpringBoneComponent>()
        || object.GetComponent<RagdollComponent>() || object.GetComponent<MotionWarpComponent>();
}

/// @note 位相分散できる入力か。ベースレイヤーだけの通常評価で、クリップとコントローラーが最新であること。
static bool PhasePoseInputsEligible(const AnimatorComponent& animator)
{
    // ベースレイヤー以外の入力やルートモーションがある場合は、通常の評価経路に戻す。
    const bool usesOnlyLegacyBasePose = animator.boneBakeMode == static_cast<int>(BoneBakeMode::LEGACY)
        && !animator.boneBake.active && animator.baseLayerMask.path.empty() && animator.layers.empty()
        && !animator.externalPose && !animator.rootMotion.Extracts();
    if (!usesOnlyLegacyBasePose) {
        return false;
    }

    // リロードや状態遷移が進行中の姿勢は再利用の対象にしない。
    return animator.clipsLoaded && animator.ClipCount() != 0
        && animator.appliedAssetGeneration == asset::AssetManager::GetAssetGeneration()
        && animator.loadedControllerPath == animator.controllerPath && animator.blendToState.empty();
}

/// @note 位相分散できる個体か。後段で姿勢を補正するリグと、毎回の評価に依存するクリップは対象外とする。
static bool PhaseActorEligible(const AnimatorComponent& animator, GameObject& owner, const SkinnedMeshRenderer& renderer)
{
    if (!owner.activeInHierarchy() || !animator.enabled || !renderer.morphWeights.empty()) {
        return false;
    }
    if (HasRigControl(owner) || !FindState(animator.states, animator.currentStateName)) {
        return false;
    }
    for (const auto& clip : animator.Clips()) {
        if (clip.hasRootMotion || !clip.events.empty() || !clip.propertyTracks.empty()) {
            return false;
        }
    }
    return true;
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
    return validPoseLod && PhasePoseInputsEligible(animator) && PhaseActorEligible(animator, owner, renderer);
}
static bool PhaseHierarchyEligible(Scene& scene,const asset::Skeleton& skeleton,const SkinnedMeshRenderer& smr)
{
    if(skeleton.rootNodeIndex<0 || static_cast<size_t>(skeleton.rootNodeIndex)>=skeleton.nodes.size()
        || smr.nodeEntities.size()!=skeleton.nodes.size() || skeleton.bones.empty()) {
        return false;
    }
    for(EntityID id:smr.nodeEntities) {
        auto* object=scene.GetGameObject(id);
        if(!object || HasRigControl(*object)) {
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
        if(!object || !evaluated[node] || !propagated[node] || HasRigControl(*object)) {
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

namespace {

/// @note 1 体ぶんの姿勢評価で共有する入力と、骨階層の同期状態。
struct PoseEvaluation {
    AnimatorComponent& animator;           ///< 評価する Animator。
    const asset::Skeleton& skeleton;       ///< 評価するスケルトン。
    Scene& scene;                          ///< ボーン GameObject を持つシーン。
    GameObject& go;                        ///< Animator を持つオブジェクト。
    SkinnedMeshRenderer& smr;              ///< スキニングメッシュ。
    renderer::ResourceManager& resources;  ///< パレットの転送先。
    float dt;                              ///< この Animator のローカル時間の進み [s]。
    std::uint64_t frameCount;              ///< 現在のフレーム番号 (SystemContext::frameCount)。
    bool hierarchyReady = false;           ///< SyncBoneHierarchy が成功済みか。

    /// @note 既存のバインドでは数値と名前だけを更新し、ノードが欠けていればコールバックが発生し得る生成経路を使う。
    /// @return ボーン階層が使える状態なら true。
    bool SyncHierarchy()
    {
        if (smr.nodeEntities.size() != skeleton.nodes.size() || !std::all_of(smr.nodeEntities.begin(), smr.nodeEntities.end(),
            [this](EntityID entity) { return scene.GetGameObject(entity) != nullptr; })) {
            BoneCbBatch::BeforeBoneHierarchy(resources);
        }
        if (!hierarchyReady) {
            hierarchyReady = SyncBoneHierarchy(scene, go, smr, skeleton);
        }
        return hierarchyReady;
    }

    /// @note 移動量ゼロのルートモーションを公開する。前フレームの delta が残ると ExtractOnly の Script が動き続ける。
    void PublishZeroRootMotion()
    {
        ProcessRootMotion(scene, animator, go, {}, dt, frameCount);
    }

    /// @note 階層を使えないときの後始末。バインド姿勢を送り、移動量ゼロを公開する。
    void PublishBindFallback()
    {
        UploadBindPose(animator, resources, &skeleton);
        PublishZeroRootMotion();
    }

    /// @note externalPose は Script が骨のローカルを直接書く構成。バインド姿勢へ戻さず、今の骨からパレットを組む。
    /// @note パレットを埋めるのは Animator だけなので、Animator を外す運用ではメッシュが動かない。
    void ApplyRestPose()
    {
        if (!SyncHierarchy()) {
            UploadBindPose(animator, resources, &skeleton);
            return;
        }
        if (animator.externalPose) {
            PublishSkeletonPose(scene, go, skeleton, smr, animator);
            return;
        }
        ApplyBindPoseToBones(scene, skeleton, smr, go);
        UploadBindPose(animator, resources, &skeleton);
    }
};

/// @note 姿勢を評価するかどうかの判断と、評価に使う設定。
struct PoseRequest {
    bool evaluatePose;                                         ///< 評価間隔が来ている (または位相分散で今フレームが担当)。
    bool allowBoneBake;                                        ///< ボーンベイクを試してよいか。
    BoneBakeFallback bakeFallback;                             ///< ボーンベイクを使えない理由。
    bool lodGatePassed;                                        ///< 姿勢 LOD の判定を通ったか。
    bool reducedInterval;                                      ///< 間引いた評価間隔で動いているか。
    animation_phase_detail::RefreshOutcome* phaseOutcome;      ///< 位相分散の結果の書き込み先。使わなければ nullptr。
};

/// @note 現在ステートで選んだクリップ列と、遷移の状態。
struct ClipSelection {
    std::vector<WeightedClip> clips;       ///< 重み付きクリップ列。
    bool hasSnapshot = false;              ///< 割り込み時の姿勢から遷移しているか。
    float targetWeight = 0.0f;             ///< 遷移先への重み。
    bool exposeBlendWeights = false;       ///< 実寄与率を公開するか。
};

/// @note 状態機械を 1 フレーム進め、割り込み用の姿勢を整える。
void StepPoseStateMachine(const PoseEvaluation& ctx)
{
    AnimatorComponent& animator = ctx.animator;
    AnimationWorkScope stateWork(AnimationWorkPart::STATE_MACHINE);
    InitStateMachine(animator);
    auto& snapshot = animator.interruptedPose;
    if (animator.blendToState.empty() || snapshot.skeleton != &ctx.skeleton ||
        snapshot.nodes.size() != ctx.skeleton.nodes.size()) {
        snapshot.nodes.clear();
    }
    const bool interrupted = TryInterruptPoseBlend(animator, ctx.skeleton);
    UpdateBlendTreeDamping(animator, ctx.dt);
    if (!interrupted) {
        UpdateStateMachine(animator, ctx.dt);
    }
    if (animator.blendToState.empty()) {
        snapshot.nodes.clear();
    }
    if (auto* currentState = FindState(animator.states, animator.currentStateName)) {
        AdvanceBlendTreePhase(animator, *currentState, animator.stateTime, ctx.dt);
    }
    if (!animator.blendToState.empty()) {
        if (auto* nextState = FindState(animator.states, animator.blendToState)) {
            AdvanceBlendTreePhase(animator, *nextState, animator.blendToTime, ctx.dt);
        }
    }
}

/// @note 重み付きクリップ列を、ベイク保持の判定に使う最大 2 本の入力へ詰める。
/// @return 2 本に収まり、ルートモーションを含まなければ true。
bool CollectHoldableBakeInputs(const std::vector<WeightedClip>& clips,
                               std::array<BoneBakeClipInput, 2>& inputs,
                               size_t& count)
{
    for (const auto& weighted : clips) {
        if (weighted.rootMotion.HasTrack()) {
            return false;
        }
        if (!weighted.clip || weighted.weight <= math::EPSILON) {
            continue;
        }
        if (count == inputs.size()) {
            return false;
        }
        inputs[count++] = {weighted.clip, weighted.ticks, weighted.weight};
    }
    return true;
}

/// @note ベイク LOD は CPU パレット、GPU 再生、境界で同じ公開結果を保持し、検証時にサンプルを進めない。
/// @return ベイク済みの姿勢をそのまま保持できるなら true。
bool CanHoldBakedPose(const PoseEvaluation& ctx, const PoseRequest& request)
{
    AnimatorComponent& animator = ctx.animator;
    if (request.evaluatePose || !request.lodGatePassed || !request.reducedInterval || !request.allowBoneBake
        || !animator.boneBake.active || animator.poseStateName != animator.currentStateName
        || !animator.blendToState.empty()) {
        return false;
    }
    AnimationWorkScope clipWork(AnimationWorkPart::CLIP_SELECTION);
    const auto* state = FindState(animator.states, animator.currentStateName);
    if (!state) {
        return false;
    }
    const auto clips = BuildStateClips(animator, *state, animator.stateTime);
    std::array<BoneBakeClipInput, 2> inputs{};
    size_t count = 0;
    return CollectHoldableBakeInputs(clips, inputs, count) && CanHoldBoneBake(animator, *ctx.smr.model,
        std::span<const BoneBakeClipInput>(inputs.data(), count));
}

/// @note 遷移やベイク条件の喪失時は即時更新し、姿勢を保持する間は対応する境界と GPU 出力も保持する。
/// @note モード 3 の安定した CPU フォールバックでは通常の距離 LOD を使い、ベイク終了時や履歴喪失時は即時更新する。
/// @return このフレームで姿勢を評価するなら true。
bool DecidePoseEvaluation(AnimatorComponent& animator, const PoseRequest& request, bool holdBakedPose)
{
    const bool forceBakeRefresh = animator.boneBake.active
        || (animator.boneBakeMode != static_cast<int>(BoneBakeMode::LEGACY)
            && animator.boneBakeMode != static_cast<int>(BoneBakeMode::GPU_POSE_SHARED))
        || (animator.boneBakeMode == static_cast<int>(BoneBakeMode::GPU_POSE_SHARED) && !animator.prevBoneMatricesValid);
    animator.poseEvaluatedThisFrame = request.evaluatePose || animator.poseStateName != animator.currentStateName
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
            .lodGatePassed = request.lodGatePassed,
            .reducedInterval = request.reducedInterval,
            .refreshEntered = animator.poseEvaluatedThisFrame});
    }
    if(request.phaseOutcome) {
        request.phaseOutcome->refreshEntered=animator.poseEvaluatedThisFrame;
    }
    return animator.poseEvaluatedThisFrame;
}

/// @note 後段の Layer / IK が読むので、配列とボーン階層は早期 return より前に必ず用意する。
/// @return 骨階層が使えず、バインド姿勢で打ち切ったら false。
bool PreparePoseStorage(PoseEvaluation& ctx, const PoseRequest& request)
{
    AnimatorComponent& animator = ctx.animator;
    const asset::Skeleton& skeleton = ctx.skeleton;
    const size_t boneCount = (std::min)(skeleton.bones.size(),
                                        static_cast<size_t>(asset::MAX_SKINNING_BONES));
    const bool retainGpuSeed = request.allowBoneBake && animator.boneBakeMode == static_cast<int>(BoneBakeMode::GPU_POSE_SHARED)
        && animator.boneBake.gpuReady && animator.boneMatrices.size() == boneCount
        && animator.nodeGlobalTransforms.size() == skeleton.nodes.size();
    if (!retainGpuSeed) {
        animator.boneMatrices.assign(boneCount, math::Matrix4::Identity());
        animator.nodeGlobalTransforms.assign(skeleton.nodes.size(), math::Matrix4::Identity());
    }
    if (skeleton.rootNodeIndex < 0 ||
        skeleton.rootNodeIndex >= static_cast<int>(skeleton.nodes.size())) {
        ctx.PublishBindFallback();
        return false;
    }
    if ((!request.allowBoneBake || animator.rootMotion.Extracts()) && !ctx.SyncHierarchy()) {
        ctx.PublishBindFallback();
        return false;
    }
    return true;
}

/// @note 現在ステート (割り込み中は遷移先) のクリップ列を選ぶ。
ClipSelection SelectCurrentClips(AnimatorComponent& animator, const AnimationState& curSt)
{
    ClipSelection selection;
    const auto& snapshot = animator.interruptedPose;
    selection.hasSnapshot = !snapshot.nodes.empty();
    selection.targetWeight = std::clamp(animator.blendWeight, 0.0f, 1.0f);
    selection.exposeBlendWeights = selection.hasSnapshot || curSt.mode != AnimationStateMode::Clip;
    AnimationWorkScope clipWork(AnimationWorkPart::CLIP_SELECTION);
    const auto* sampleState = selection.hasSnapshot ? FindState(animator.states, animator.blendToState) : &curSt;
    if (sampleState) {
        selection.clips = BuildStateClips(animator, *sampleState,
            selection.hasSnapshot ? animator.blendToTime : animator.stateTime);
    }
    return selection;
}

/// @note 遷移中は現クリップへ遷移先のクリップを重み付きで連結する。遷移先が空なら遷移を打ち切る。
void BlendNextStateClips(AnimatorComponent& animator, ClipSelection& selection)
{
    if (selection.hasSnapshot || animator.blendToState.empty()) {
        return;
    }
    const AnimationState* nextSt = FindState(animator.states, animator.blendToState);
    selection.exposeBlendWeights = true;
    auto nextClips = nextSt
        ? BuildStateClips(animator, *nextSt, animator.blendToTime)
        : std::vector<WeightedClip>{};

    if (!nextClips.empty()) {
        AppendBlendedClips(selection.clips, nextClips, selection.targetWeight);
    } else {
        // 遷移先クリップが無ければ遷移を打ち切り、現クリップ単独で続ける。
        animator.blendToState.clear();
        animator.blendWeight = 0.0f;
    }
}

/// @note 最終姿勢への実寄与率を公開する。遷移元と遷移先で同じクリップを使う場合は合算する。
void PublishBlendWeights(AnimatorComponent& animator, const ClipSelection& selection)
{
    const auto& snapshot = animator.interruptedPose;
    const float targetWeight = selection.targetWeight;
    if (selection.hasSnapshot) {
        for (const auto& [name, weight] : snapshot.clipWeights) {
            const float contribution = weight * (1.0f - targetWeight);
            if (contribution > math::EPSILON) {
                animator.currentBlendWeights.emplace_back(name, contribution);
            }
        }
    }
    for (const auto& weighted : selection.clips) {
        const float contribution = weighted.weight * (selection.hasSnapshot ? targetWeight : 1.0f);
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

/// @note クリップごとの IK Weight を重みで合成し、割り込み中は割り込み前の値と補間する。
void UpdateCurrentIKWeight(AnimatorComponent& animator, const ClipSelection& selection)
{
    animator.currentIKWeight = 0.0f;
    for (const auto& weighted : selection.clips) {
        animator.currentIKWeight += weighted.ikWeight * weighted.weight;
    }
    if (selection.hasSnapshot) {
        animator.currentIKWeight = std::lerp(animator.interruptedPose.ikWeight, animator.currentIKWeight, selection.targetWeight);
    }
    animator.currentIKWeight = std::clamp(animator.currentIKWeight, 0.0f, 1.0f);
}

/// @note ボーンベイクを試す。割り込み中は使えず、ルートモーションがあるときも使わない。
/// @return ベイクの評価に成功して姿勢が確定したら true。
bool TryEvaluateBakedPose(const PoseEvaluation& ctx, const ClipSelection& selection, bool rootControl)
{
    AnimatorComponent& animator = ctx.animator;
    if (selection.hasSnapshot) {
        animator.boneBake.fallback = BoneBakeFallback::INVALID_SOURCE;
        return false;
    }
    std::vector<BoneBakeClipInput> bakeClips;
    bakeClips.reserve(selection.clips.size());
    for (const auto& weighted : selection.clips) {
        if (weighted.clip && weighted.weight > math::EPSILON) {
            bakeClips.push_back({weighted.clip, weighted.ticks, weighted.weight});
        }
    }
    if (rootControl) {
        animator.boneBake.fallback = BoneBakeFallback::ROOT_MOTION;
        return false;
    }
    if (!TryEvaluateBoneBake(animator, *ctx.smr.model, bakeClips)) {
        return false;
    }
    if (auto* row = CurrentAnimationWorkRow()) {
        ++row->poseBakedSuccesses;
    }
    return true;
}

/// @note クリップをブレンドしてボーンの姿勢を評価し、スケルトンのポーズを公開する。
void EvaluateBlendedPose(PoseEvaluation& ctx, const PoseRequest& request, const ClipSelection& selection)
{
    AnimatorComponent& animator = ctx.animator;
    // 階層を同期してから、ローカルポーズのワークスペースを用意する。
    if (!ctx.SyncHierarchy()) {
        ctx.PublishBindFallback();
        return;
    }
    BlendedLocalPoseWorkspace localPoses(ctx.skeleton, selection.clips, animator.interruptedPose.nodes, selection.targetWeight);
    auto& evaluationVisited = localPoses.EvaluationVisited();
    {
    // クリップをブレンドしてノードのポーズを評価する。
    AnimationWorkScope fkWork(AnimationWorkPart::LEGACY_FK);
    EvaluateNBlendedNodeRecursive(
        { ctx.skeleton, selection.clips, animator.boneMatrices, animator.nodeGlobalTransforms,
          evaluationVisited, localPoses, CurrentAnimationWorkRow() },
        ctx.skeleton.rootNodeIndex, math::Matrix4::Identity());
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
    ApplyNBlendedPoseToBones(ctx.scene, ctx.skeleton, selection.clips, ctx.smr,
                             animator.baseLayerMask.loaded ? &animator.baseLayerMask.asset : nullptr,
                             localPoses);
    }

    AnimationWorkScope propagationWork(AnimationWorkPart::PROPAGATION_REBUILD);
    auto& propagationVisited = localPoses.PropagationVisited();
    PublishSkeletonPose(ctx.scene, ctx.go, ctx.skeleton, ctx.smr, animator, propagationVisited);
    if(request.phaseOutcome && request.phaseOutcome->verifySuccess) {
        request.phaseOutcome->successfulLegacy=SuccessfulPhaseLegacyPose(ctx.scene,ctx.skeleton,ctx.smr,animator,evaluationVisited,propagationVisited);
    }
}

/// @note 状態機械の更新、姿勢評価の判断、クリップの選択、ベイクまたはブレンド評価を順に行う。
void RunStateMachineAnimatorPath(PoseEvaluation& ctx, const PoseRequest& request)
{
    AnimatorComponent& animator = ctx.animator;
    StepPoseStateMachine(ctx);

    const bool holdBakedPose = CanHoldBakedPose(ctx, request);
    if (!DecidePoseEvaluation(animator, request, holdBakedPose)) {
        return;
    }
    animator.boneBake.active = false;
    animator.boneBake.fallback = request.bakeFallback;
    animator.poseStateName = animator.currentStateName;
    animator.poseUpdateElapsed = 0.0f;
    ++animator.poseEvaluationCount;

    const AnimationState* curSt = FindState(animator.states, animator.currentStateName);
    animator.currentBlendWeights.clear();
    animator.currentBlendDuration = 0.0f;
    if (!PreparePoseStorage(ctx, request)) {
        return;
    }

    // 評価できるクリップが無くても移動量ゼロを公開する。前フレームの delta が残ると ExtractOnly の Script が動き続ける。
    if (!curSt) {
        ctx.ApplyRestPose();
        ctx.PublishZeroRootMotion();
        return;
    }
    ClipSelection selection = SelectCurrentClips(animator, *curSt);
    if (selection.clips.empty()) {
        ctx.ApplyRestPose();
        ctx.PublishZeroRootMotion();
        return;
    }
    animator.currentBlendDuration = GetStateDuration(animator, *curSt);
    BlendNextStateClips(animator, selection);
    if (selection.exposeBlendWeights) {
        PublishBlendWeights(animator, selection);
    }
    UpdateCurrentIKWeight(animator, selection);

    // 遷移中は clips に遷移元・遷移先が weight 付きで入るので、移動量も姿勢と同じ比率で混ざる。
    // ルートモーションを使うクリップがあれば、先に階層を同期して処理する。
    const bool rootControl = std::any_of(selection.clips.begin(), selection.clips.end(), [](const auto& weighted) { return weighted.rootMotion.HasTrack(); });
    if (rootControl && !ctx.SyncHierarchy()) {
        ctx.PublishBindFallback();
        return;
    }
    ProcessRootMotion(ctx.scene, animator, ctx.go, selection.clips, ctx.dt, ctx.frameCount);

    if (request.allowBoneBake && TryEvaluateBakedPose(ctx, selection, rootControl)) {
        return;
    }
    EvaluateBlendedPose(ctx, request, selection);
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

/// @note 1 回のフレーム更新で、全 Animator に共通する入力。
struct AnimatorFrame {
    Scene& scene;                          ///< 更新対象のシーン。
    renderer::ResourceManager& resources;  ///< パレットの転送先。
    float dt;                              ///< この Animator のローカル時間の進み [s]。
    std::uint64_t frameCount;              ///< 現在のフレーム番号 (SystemContext::frameCount)。
};

/// @note 骨がなくてもステートを進め、Root Motion・イベント・プロパティの副作用を適用する。
void AdvanceWithoutSkeleton(const AnimatorFrame& frame, GameObject& go, AnimatorComponent& animator,
                            SkinnedMeshRenderer* smr, float previousTime)
{
    animator.boneBake = {};
    const asset::AnimationClip* clip = AdvanceStateMachineAnimator(animator, frame.dt);
    if (clip) {
        const float currentTime = animator.stateTime;
        const double tps = clip->ticksPerSecond > 0.0 ? clip->ticksPerSecond : 30.0;
        ProcessRootMotion(frame.scene, animator, go,
            { WeightedClip{ clip, nullptr,
                            static_cast<double>(currentTime) * tps, 1.0f, 1.0f,
                            ResolveRootMotion(animator, *clip),
                            animator.speed < 0.0f } },
            frame.dt, frame.frameCount);
        ApplyClipSideEffects({ go, animator, smr, frame.frameCount }, *clip,
                             previousTime, currentTime, true);
        if (smr) {
            UpdateMorphVertexBuffers(*smr, frame.resources);
        }
    }
    UploadBindPose(animator, frame.resources);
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

/// @note AnimatorSystem::Update の 1 フレームで、全 Animator に共通する入力。
struct UpdateFrame {
    SystemContext& ctx;                                  ///< このフレームのシステム文脈。
    Scene& scene;                                        ///< 更新対象のシーン。
    renderer::ResourceManager& resources;                ///< パレットの転送先。
    AnimationActorFrame& actorFrame;                     ///< アクター単位の診断収集。
    BoneCbBatch& compatibilityBatch;                     ///< 互換バッチの送信先。
    const std::vector<math::Vector3>& cameraPositions;   ///< 有効なカメラのワールド位置。
    bool phaseEnabled;                                   ///< 位相分散がこのフレームで有効か。
    bool automaticBatch;                                 ///< 自動バッチが有効か。
    bool requestedBatch;                                 ///< 互換バッチが要求されているか。
};

/// @note 1 体の Animator の更新で共有する状態。
struct ActorUpdate {
    const UpdateFrame& frame;                        ///< フレーム共通の入力。
    EntityID id;                                     ///< 更新中のエンティティ。
    GameObject& go;                                  ///< Animator を持つオブジェクト。
    AnimatorComponent& animator;                     ///< 更新する Animator。
    animation_actor_detail::ActorRow* observation;   ///< 診断行。収集しなければ nullptr。
    SkinnedMeshRenderer* smr = nullptr;              ///< スキンドメッシュ。無ければ nullptr。
    const asset::Skeleton* skeleton = nullptr;       ///< スケルトン。無ければ nullptr。
    float dt = 0.0f;                                 ///< ローカル時間の進み [s]。
    float previousTime = 0.0f;                       ///< 更新前のステート時間 [s]。
};

/// @note 姿勢の LOD の判断結果。
struct PoseLod {
    bool safeLod = false;     ///< LOD に安全な条件が揃っているか。
    float interval = 0.0f;    ///< 評価間隔 [s]。0 は毎フレーム評価する。
};

/// @note 更新対象から外れたアクターを診断へ数え、位相分散の登録を取り消す。
void ExcludeActor(const UpdateFrame& frame, EntityID id, uint32_t reason)
{
    if (frame.actorFrame.Active()) {
        frame.actorFrame.CountExcluded(reason);
    }
    if (frame.phaseEnabled) {
        CancelAnimationPhaseDistribution(PhaseKey(frame.scene, id));
    }
}

/// @note ボーンベイクのフォールバックが変わったら、ログへ出す。
void ReportBoneBakeFallback(const ActorUpdate& actor)
{
    AnimatorComponent& animator = actor.animator;
    if (animator.boneBake.fallback == animator.boneBake.reportedFallback) {
        return;
    }
    BoneCbBatch::BeforeBoneHierarchy(actor.frame.resources);
    FBZZ_LOG_DEBUG("BoneBake '%s': %s (source status=%d)", actor.go.name.c_str(),
        BoneBakeFallbackName(animator.boneBake.fallback), static_cast<int>(animator.boneBake.bakeStatus));
    animator.boneBake.reportedFallback = animator.boneBake.fallback;
}

/// @note レイヤー・マスク・ルートモーション・イベントなどが無ければ、バッチ評価に載せられる。
bool CanBatchActor(const AnimatorComponent& animator)
{
    bool canBatch = animator.boneBakeMode != static_cast<int>(BoneBakeMode::LEGACY)
        && !animator.boneBakeRequireCpuBones && !animator.externalPose && animator.layers.empty()
        && animator.baseLayerMask.path.empty() && animator.clipsLoaded
        && animator.appliedAssetGeneration == asset::AssetManager::GetAssetGeneration()
        && animator.loadedControllerPath == animator.controllerPath
        && !animator.rootMotion.Extracts() && animator.rootMotion.source == RootMotionSource::ClipDefined;
    for (const auto& clip : animator.Clips()) {
        canBatch &= !clip.hasRootMotion && clip.events.empty() && clip.propertyTracks.empty();
    }
    for (const auto& state : animator.states) {
        canBatch &= state.mode == AnimationStateMode::Clip;
    }
    return canBatch;
}

/// @note GPU の姿勢が準備でき、他の IK 系システムが無ければ、自動バッチの対象にする。
bool IsPreparedBatchActor(const ActorUpdate& actor)
{
    const UpdateFrame& frame = actor.frame;
    const AnimatorComponent& animator = actor.animator;
    Scene& scene = frame.scene;
    EntityID batchRendererId = EntityID::INVALID;
    const auto* batchRenderer = frame.automaticBatch ? LivePhaseRenderer(actor.go, batchRendererId) : nullptr;
    return frame.automaticBatch && animator.skinningBuffer.IsValid() && animator.prevSkinningBuffer.IsValid()
        && animator.boneBake.gpuReady && animator.boneBake.gpuOwner == frame.resources.GetInstanceId()
        && animator.boneBake.gpuEpoch.IsCurrent(frame.resources)
        && scene.GetEntities<IKSolverComponent>().empty() && scene.GetEntities<SpringBoneComponent>().empty()
        && scene.GetEntities<RagdollComponent>().empty()
        && scene.GetEntities<MotionWarpComponent>().empty() && batchRenderer && batchRenderer->model
        && batchRenderer->skinnedBufferModel == batchRenderer->model
        && batchRenderer->morphWeights == batchRenderer->appliedMorphWeights
        && batchRenderer->morphVertexBuffers.size() == batchRenderer->model->meshes.size()
        && AreBoneBakeAssetsPrepared(animator, *batchRenderer->model);
}

/// @note アセットを更新し、スキニング用の定数バッファを用意して、前フレームの確定ポーズを保存する。
void PrepareAnimatorFrame(const ActorUpdate& actor)
{
    AnimatorComponent& animator = actor.animator;
    renderer::ResourceManager& resources = actor.frame.resources;
    // このフレームのイベントと姿勢の評価状態を初期化する。
    animator.firedEvents.clear();
    // 姿勢を保持する間は、次の姿勢またはバインド姿勢へ切り替えるまで対応するカリング境界を使う。
    animator.poseEvaluatedThisFrame = false;

    RefreshAnimatorAssets(animator);

    if (!animator.skinningBuffer.IsValid()) {
        animator.skinningBuffer = resources.Buffers().CreateConstant(sizeof(SkinningCB));
    }
    if (!animator.prevSkinningBuffer.IsValid()) {
        animator.prevSkinningBuffer = resources.Buffers().CreateConstant(sizeof(SkinningCB));
    }

    // 上書き直前の boneMatrices が、IKSystem / SpringBoneSystem の補正込みの前フレーム確定ポーズ。
    SnapshotPreviousBonePalette(animator, resources);
    if (animator.boneBake.invalidateHistory) {
        if (actor.observation) {
            actor.observation->previousHistoryInvalidatedAfterSnapshot = true;
        }
        animator.prevBoneMatricesValid = false;
        animator.boneBake.invalidateHistory = false;
    }
}

/// @note SkinnedMeshRenderer のモデルを読み込み、スケルトンとボーンベイクのアセットを用意する。
void BindActorSkeleton(ActorUpdate& actor)
{
    AnimatorComponent& animator = actor.animator;
    // SkinnedMeshRenderer が自身に無ければ直下の子から探す (submesh 分割階層)。
    auto* smr = bone_pose_detail::FindSkinnedMeshRenderer(actor.go);
    if (smr && !smr->model && !smr->modelPath.empty()) {
        smr->model = asset::AssetManager::LoadAndGet<asset::Model>(smr->modelPath);
    }

    const asset::Skeleton* skeleton = nullptr;
    if (smr && smr->model && smr->model->skeleton) {
        skeleton = smr->model->skeleton.get();
    }
    if (skeleton && smr->model) {
        AnimationWorkScope preparationWork(AnimationWorkPart::BAKE_PREPARATION);
        PrepareBoneBakeAssets(animator, *smr->model);
    }
    if (auto* row = CurrentAnimationWorkRow()) {
        ++row->animators;
        if (skeleton) {
            row->boneMatrices += skeleton->bones.size();
        }
    }

    // AutoDetect のトラック解決は Skeleton を持たない BuildStateClips からも呼ばれるので、ルート名を焼いておく。
    animator.skeletonRootNodeName.clear();
    if (skeleton && skeleton->rootNodeIndex >= 0 &&
        static_cast<size_t>(skeleton->rootNodeIndex) < skeleton->nodes.size()) {
        animator.skeletonRootNodeName =
            skeleton->nodes[static_cast<size_t>(skeleton->rootNodeIndex)].name;
    }
    actor.smr = smr;
    actor.skeleton = skeleton;
}

/// @note 診断の観測へ、アクターの更新完了を渡す。観測していなければ何もしない。
void FinishObservedActor(const ActorUpdate& actor)
{
    if (!actor.observation) {
        return;
    }
    const UpdateFrame& frame = actor.frame;
    frame.actorFrame.FinishActor(actor.observation, frame.scene, frame.resources.Lifetime().FrameStamp(),
        frame.scene.GetRenderSceneGeneration(), frame.resources.Lifetime().CurrentEpoch().GetGeneration(),
        frame.resources.GetInstanceId());
}

/// @note LOD が飛ばせるのは姿勢評価だけ。ルートモーションや補正が必要な Actor は毎回評価する。
/// @note 姿勢の LOD (評価の間引き) を決める。最も近いカメラとの距離から、評価の間隔を近・中・遠の 3 段階で決める。
PoseLod DecidePoseLod(const ActorUpdate& actor)
{
    AnimatorComponent& animator = actor.animator;
    const std::vector<math::Vector3>& cameraPositions = actor.frame.cameraPositions;
    PoseLod lod;
    // クリップがプロパティトラックを持たず、LOD に安全な条件が揃っているかを調べる。
    const AnimationState* lodState = FindState(animator.states, animator.currentStateName);
    bool poseOnlyClips = animator.ClipCount() != 0;
    if (animator.poseLodEnabled)
        for (const auto& clip : animator.Clips()) {
            poseOnlyClips &= clip.propertyTracks.empty();
        }
    lod.safeLod = animator.poseLodEnabled && lodState && poseOnlyClips
        && animator.blendToState.empty() && !animator.externalPose
        && !animator.rootMotion.Extracts() && animator.layers.empty()
        && !HasRigControl(actor.go) && !cameraPositions.empty();
    if (lod.safeLod) {
        const float nearestSq = FindNearestCameraDistanceSquared(cameraPositions, actor.go.transform.worldPosition);
        const float nearDistance = (std::max)(0.0f, animator.poseLodNearDistance);
        const float farDistance = (std::max)(nearDistance, animator.poseLodFarDistance);
        uint32_t band = 0;
        if (nearestSq > farDistance * farDistance) {
            band = 2;
            lod.interval = animator.poseLodFarInterval;
        } else if (nearestSq > nearDistance * nearDistance) {
            band = 1;
            lod.interval = animator.poseLodMidInterval;
        }
        if (actor.observation) {
            actor.observation->lodBandAvailable = true;
            actor.observation->nearestCameraDistanceSquared = nearestSq;
            actor.observation->selectedLodBand = band;
        }
        if (!std::isfinite(lod.interval)) {
            lod.interval = 0.0f;
        }
        lod.interval = std::clamp(lod.interval, 0.0f, 1.0f);
    }
    // LOD の判断を観測へ記録する。
    if (actor.observation) {
        actor.observation->posePathStatus = 1;
        actor.observation->lodDecisionAvailable = true;
        actor.observation->safeLod = lod.safeLod;
        actor.observation->effectiveInterval = lod.interval;
        actor.observation->elapsedBeforeAdd = animator.poseUpdateElapsed;
    }
    return lod;
}

/// @note 経過時間を足して、今フレームで姿勢を評価するかを決め、その理由をビットの組として観測へ記録する。
bool DecideDueEvaluation(const ActorUpdate& actor, const PoseLod& lod)
{
    AnimatorComponent& animator = actor.animator;
    const float interval = lod.interval;
    animator.poseUpdateElapsed += (std::max)(0.0f, actor.frame.ctx.dt);
    const bool evaluatePose = interval == 0.0f || animator.poseSkeleton != actor.skeleton || animator.boneMatrices.empty()
        || animator.poseUpdateElapsed + math::EPSILON >= interval;
    if (actor.observation) {
        actor.observation->elapsedAtDecision = animator.poseUpdateElapsed;
        actor.observation->dueArgument = evaluatePose;
        actor.observation->dueReasons=(interval==0.0f?animation_actor_detail::ZERO_INTERVAL:0u)
            |(animator.poseSkeleton!=actor.skeleton?animation_actor_detail::SKELETON_CHANGED:0u)
            |(animator.boneMatrices.empty()?animation_actor_detail::EMPTY_PALETTE:0u)
            |(animator.poseUpdateElapsed+math::EPSILON>=interval?animation_actor_detail::ELAPSED_THRESHOLD:0u);
    }
    return evaluatePose;
}

/// @note 位相分散の券を用意し、対象外の個体は登録を取り消す。
PhaseRun PreparePhaseRun(const ActorUpdate& actor, const PoseLod& lod, bool evaluatePose)
{
    const UpdateFrame& frame = actor.frame;
    Scene& scene = frame.scene;
    AnimatorComponent& animator = actor.animator;
    PhaseRun phaseRun;
    EntityID rendererID = EntityID::INVALID;
    auto* liveRenderer = LivePhaseRenderer(actor.go, rendererID);
    if (liveRenderer) {
        phaseRun.ticket = PrepareAnimationPhaseDistribution(PhaseKey(scene, actor.id),
            PhaseSource(scene, frame.resources, animator, *liveRenderer, rendererID, frame.ctx.frameCount), lod.interval,
            PhaseEligible(animator, actor.go, *liveRenderer, lod.safeLod, lod.interval));
    } else {
        CancelAnimationPhaseDistribution(PhaseKey(scene, actor.id));
    }
    if (phaseRun.ticket.credit > 0 && (!liveRenderer || !liveRenderer->model || !liveRenderer->model->skeleton
        || !PhaseHierarchyEligible(scene, *liveRenderer->model->skeleton, *liveRenderer))) {
        CancelAnimationPhaseDistribution(phaseRun.ticket.key);
        phaseRun.ticket.credit = 0;
    }
    phaseRun.outcome.verifySuccess = phaseRun.ticket.canSeed;
    phaseRun.creditDue = animation_phase_detail::CreditDue(evaluatePose, animator.poseUpdateElapsed, lod.interval, phaseRun.ticket.credit);
    if (phaseRun.creditDue) {
        CountAnimationPhaseCreditDue();
    }
    return phaseRun;
}

/// @note 状態機械と姿勢評価を実行し、評価経路の診断カウンターを更新する。
void RunActorPose(const ActorUpdate& actor, const PoseLod& lod, bool evaluatePose, std::optional<PhaseRun>& phaseRun)
{
    const UpdateFrame& frame = actor.frame;
    AnimatorComponent& animator = actor.animator;
    const BoneBakeFallback bakeFallback = ResolveBoneBakeFallback(
        frame.scene, actor.go, animator, *actor.smr, frame.cameraPositions);
    const bool allowBoneBake = bakeFallback == BoneBakeFallback::NONE;
    // 診断の基準値はスカラーだけであり、既存のスケジューリングと姿勢評価の判断に反映しない。
    auto* observation = CurrentAnimationWorkRow();
    const uint64_t bindCallsBefore = observation ? observation->bindPaletteUpdateCalls : 0;
    const uint64_t fkCallsBefore = observation ? observation->poseLegacyFkCalls : 0;
    const uint64_t bakedSuccessesBefore = observation ? observation->poseBakedSuccesses : 0;
    PoseEvaluation evaluation{ animator, *actor.skeleton, frame.scene, actor.go, *actor.smr, frame.resources,
        actor.dt, frame.ctx.frameCount };
    RunStateMachineAnimatorPath(evaluation, {
        evaluatePose || (phaseRun && phaseRun->creditDue), allowBoneBake, bakeFallback,
        lod.safeLod, lod.interval > 0.0f, phaseRun ? &phaseRun->outcome : nullptr });
    if (observation && animator.poseEvaluatedThisFrame) {
        const bool bindFallback = observation->bindPaletteUpdateCalls != bindCallsBefore;
        if (bindFallback) {
            ++observation->poseBindFallbackActors;
        }
        if (!bindFallback && observation->poseLegacyFkCalls == fkCallsBefore && observation->poseBakedSuccesses == bakedSuccessesBefore) {
            ++observation->poseOtherRefreshActors;
        }
    }
}

/// @note CPU 評価を保留していたベイクを実体化する。
/// @return 実体化中にコンポーネントやスケルトンが変わり、以降の反映を打ち切るなら false。
bool MaterializeDeferredCpuBake(const ActorUpdate& actor)
{
    AnimatorComponent& animator = actor.animator;
    if (!animator.boneBake.active) {
        animator.boneBake.cpuDeferred = false;
    }
    if (animator.boneBake.previousCpuDeferred && !animator.boneBake.cpuDeferred) {
        Scene& scene = actor.frame.scene;
        renderer::ResourceManager& resources = actor.frame.resources;
        const EntityID id = actor.id;
        const auto lifetime = scene.GetComponentLifetime<AnimatorComponent>(id);
        const auto generation = scene.GetRenderSceneGeneration();
        const auto assetGeneration = asset::AssetManager::GetAssetGeneration();
        const auto owner = resources.GetInstanceId();
        const auto epoch = resources.Lifetime().CurrentEpoch();
        BoneCbBatch::BeforeBoneHierarchy(resources);
        MaterializeBoneBakeCpu(animator, resources, false);
        // ネイティブ更新中に編集が走り得るため、以前のコンポーネントやスケルトンを通して姿勢を反映しない。
        if (scene.GetRenderSceneGeneration() != generation || scene.GetGameObject(id) != &actor.go
            || scene.GetComponent<AnimatorComponent>(id) != &animator || scene.GetComponentLifetime<AnimatorComponent>(id) != lifetime
            || asset::AssetManager::GetAssetGeneration() != assetGeneration || resources.GetInstanceId() != owner
            || !epoch.IsCurrent(resources)) {
            return false;
        }
    }
    animator.poseSkeleton = actor.skeleton;
    return true;
}

/// @note 追加レイヤーとクリップの副作用を適用してから、最終姿勢に合う描画境界を更新する。
void ApplyEffectsAndBounds(const ActorUpdate& actor)
{
    AnimatorComponent& animator = actor.animator;
    AnimationWorkScope effectWork(AnimationWorkPart::SIDE_EFFECTS_BOUNDS);
    ApplyAnimationLayers(animator, *actor.skeleton, actor.frame.scene, actor.go, *actor.smr, actor.dt);

    const asset::AnimationClip* effectClip = ResolveStateMachineEffectClip(animator);
    if (effectClip) {
        const float currentTime = animator.stateTime;
        ApplyClipSideEffects({ actor.go, animator, actor.smr, actor.frame.ctx.frameCount }, *effectClip,
                             actor.previousTime, currentTime, false);
    }
    UpdateMorphVertexBuffers(*actor.smr, actor.frame.resources);
    if (animator.poseEvaluatedThisFrame) {
        UpdateSkinnedBounds(animator, *actor.skeleton);
    }
}

/// @note 位相分散の結果を確定する。コールバック後に再取得できるよう、記録にはスカラーの識別値だけを保持する。
void CompletePhaseRun(const ActorUpdate& actor, const PoseLod& lod, const PhaseRun& phaseRun)
{
    const UpdateFrame& frame = actor.frame;
    Scene& scene = frame.scene;
    const auto key = PhaseKey(scene, actor.id);
    const auto* live = scene.GetComponent<AnimatorComponent>(actor.id);
    auto* owner = scene.GetGameObject(actor.id);
    EntityID rendererID = EntityID::INVALID;
    auto* liveRenderer = owner ? LivePhaseRenderer(*owner, rendererID) : nullptr;
    const bool coherent = key == phaseRun.ticket.key && live && owner && liveRenderer
        && PhaseSource(scene, frame.resources, *live, *liveRenderer, rendererID, frame.ctx.frameCount) == phaseRun.ticket.source
        && PhaseEligible(*live, *owner, *liveRenderer, lod.safeLod, lod.interval)
        && (!phaseRun.outcome.successfulLegacy || (liveRenderer->model && liveRenderer->model->skeleton
            && PhaseHierarchyEligible(scene, *liveRenderer->model->skeleton, *liveRenderer)));
    CompleteAnimationPhaseDistribution(phaseRun.ticket, phaseRun.outcome, coherent);
}

/// @note 評価した姿勢の種類 (通常・CPU ベイク・GPU ベイク) を診断へ数える。
void CountPoseKind(const AnimatorComponent& animator)
{
    auto* row = CurrentAnimationWorkRow();
    if (!row) {
        return;
    }
    if (!animator.boneBake.active) {
        ++row->legacyPoses;
    } else if (animator.boneBakeMode >= static_cast<int>(BoneBakeMode::GPU_SHARED)) {
        ++row->bakedGpuPoses;
    } else {
        ++row->bakedCpuPoses;
    }
}

/// @note 現在のパレットを定数バッファへ送る。保持した姿勢の再転送を省き、GPU で確定する姿勢はその経路に転送を任せる。
void UploadCurrentPalette(const ActorUpdate& actor)
{
    AnimatorComponent& animator = actor.animator;
    if (!animator.poseEvaluatedThisFrame || animator.boneBake.cpuDeferred) {
        return;
    }
    AnimationWorkScope currentCbWork(AnimationWorkPart::CURRENT_CB);
    if (auto* row = CurrentAnimationWorkRow()) {
        ++row->currentPaletteUpdateCalls;
        row->currentPaletteApiBytes += asset::MAX_SKINNING_BONES * sizeof(math::Matrix4);
    }
    BoneCbBatch::UpdatePalette(actor.frame.resources, animator.skinningBuffer, animator.boneMatrices);
}

/// @note 骨格のある Animator の姿勢を評価し、副作用と境界を更新して、描画用パレットを送る。
void UpdateSkinnedActor(const ActorUpdate& actor)
{
    const UpdateFrame& frame = actor.frame;
    const PoseLod lod = DecidePoseLod(actor);
    const bool evaluatePose = DecideDueEvaluation(actor, lod);
    // 姿勢を評価する。ボーンベイクが使えるなら先に試し、使えなければ通常のクリップ評価に戻す。
    std::optional<PhaseRun> phaseRun;
    if (frame.phaseEnabled) {
        phaseRun = PreparePhaseRun(actor, lod, evaluatePose);
    }
    RunActorPose(actor, lod, evaluatePose, phaseRun);
    if (!MaterializeDeferredCpuBake(actor)) {
        return;
    }
    ApplyEffectsAndBounds(actor);
    CountPoseKind(actor.animator);
    FinishObservedActor(actor);
    if (phaseRun) {
        CompletePhaseRun(actor, lod, *phaseRun);
    }
    UploadCurrentPalette(actor);
}

/// @note 1 体の Animator を更新する。一時停止・停止中・骨格なしは、それぞれ専用の経路へ分ける。
void UpdateActor(const UpdateFrame& frame, EntityID id)
{
    SystemContext& ctx = frame.ctx;
    Scene& scene = frame.scene;
    GameObject* gameObject = scene.GetGameObject(id);
    if (!gameObject || !gameObject->activeInHierarchy()) {
        ExcludeActor(frame, id, gameObject ? 1u : 0u);
        return;
    }
    GameObject& go = *gameObject;

    // 対象の Animator を取り、バッチ評価に載せられるかを判定する。
    // Animator が無い、または無効なら、除外として数えて次へ進む。
    auto* animator = go.GetComponent<AnimatorComponent>();
    if (!animator || !animator->enabled) {
        ExcludeActor(frame, id, animator ? 3u : 2u);
        return;
    }
    // 一時停止中は、前の姿勢を保って次へ進む。
    if (!ctx.simulating && ctx.playing) {
        if (AnimationPhaseDistributionEnabled()) {
            CancelAnimationPhaseDistribution(PhaseKey(scene, id));
        }
        HoldPausedPose(*animator, frame.resources, ctx.frameCount);
        return;
    }
    // このアクターの観測を始める。
    auto* actorObservation = frame.actorFrame.Active() ? frame.actorFrame.BeginActor(id.index, id.generation,
        scene.GetComponentLifetime<AnimatorComponent>(id), ctx.dt, animator->localTimeScale) : nullptr;
    AnimationActorScope actorScope(actorObservation);
    ActorUpdate actor{ frame, id, go, *animator, actorObservation };
    ReportBoneBakeFallback(actor);
    // バッチの対象かを記録し、このフレームの時間の進みを決める。
    const bool preparedActor = IsPreparedBatchActor(actor);
    frame.compatibilityBatch.SetActorEligible(CanBatchActor(*animator)
        && ((frame.requestedBatch && animator->boneBake.active) || preparedActor));
    actor.dt = ctx.dt * std::clamp(animator->localTimeScale, 0.0f, 8.0f);
    PrepareAnimatorFrame(actor);
    BindActorSkeleton(actor);

    // 再生は Play Mode のみ。停止中はバインドポーズで静止させる (モーション確認は Animation Preview の役目)。
    if (!ctx.simulating) {
        if (AnimationPhaseDistributionEnabled()) {
            CancelAnimationPhaseDistribution(PhaseKey(scene, id));
        }
        PublishStoppedPose(scene, go, *animator, actor.smr, actor.skeleton, frame.resources);
        return;
    }

    // 状態機械を進めて、再生時間と状態の遷移を更新する。
    actor.previousTime = animator->stateTime;
    if (actorObservation && !actor.skeleton) {
        actorObservation->posePathStatus = 2;
    }
    if (!actor.skeleton) {
        if (frame.phaseEnabled) {
            CancelAnimationPhaseDistribution(PhaseKey(scene, id));
        }
        AdvanceWithoutSkeleton({ scene, frame.resources, actor.dt, ctx.frameCount }, go, *animator, actor.smr,
                               actor.previousTime);
        FinishObservedActor(actor);
        return;
    }
    UpdateSkinnedActor(actor);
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
    AnimationActorFrame actorFrame(ctx.simulating,{resources.Lifetime().FrameStamp(),scene.GetRenderSceneGeneration(),resources.Lifetime().CurrentEpoch().GetGeneration(),resources.GetInstanceId()},ctx.frameCount,ctx.deltaTime,ctx.unscaledDeltaTime);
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
    const UpdateFrame frame{ ctx, scene, resources, actorFrame, compatibilityBatch, cameraPositions,
        phaseEnabled, automaticBatch, requestedBatch };
    for (EntityID id : animatorEntities) {
        UpdateActor(frame, id);
    }
}

}
