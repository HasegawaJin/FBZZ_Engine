/// @file    AnimatorPoseBlend.cpp
/// @brief   スケルトンのノードごとのポーズ合成と、スキニングパレットのアップロード。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp から役割ごとに分けた。関数の中身と呼び出し順は変えていない。
#include "AnimatorSystemInternal.hpp"
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>
#include <Engine/Scene/Animation/SkinnedPoseBounds.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/Animation/Clips/AnimationSampling.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/Scalar/MathUtils.hpp>

namespace fbzz::scene {

using asset::SampleVectorKeys;
using asset::SampleQuaternionKeys;


namespace animator_system_detail {

namespace {

/// @brief ノード名に対応するトラックを探す。完全一致を優先し、無ければ正規化名で照合する。
/// @note FBX は exporter 次第でチャンネル名が揺れる (mixamorig:RightFoot / RightFoot / *_$AssimpFbx$_PreRotation)。
/// @note 正規化規則は asset::CanonicalNodeName に集約し、インポーターと共有する。
/// @return 見つからなければ nullptr。
const asset::NodeAnimationTrack* FindTrack(const asset::AnimationClip& clip,
                                           const std::string& nodeName)
{
    for (const auto& track : clip.tracks)
        if (track.nodeName == nodeName) {
            return &track;
        }

    const std::string canonicalNodeName = asset::CanonicalNodeName(nodeName);
    for (const auto& track : clip.tracks)
        if (asset::CanonicalNodeName(track.nodeName) == canonicalNodeName) {
            return &track;
        }

    return nullptr;
}

/// @brief ポーズからルート成分をバインド姿勢へ戻す。
/// @note 軸はクリップ側フラグではなく ResolvedRootMotion で決める (直接読むと抽出停止中も前進が消える)。
void StripRootMotionFromPose(const asset::SkeletonNode& node,
                             const ResolvedRootMotion& rootMotion,
                             math::Vector3& translation,
                             math::Quaternion& rotation)
{
    if (rootMotion.stripXZ) {
        translation.x = node.bindTranslation.x;
        translation.z = node.bindTranslation.z;
    }
    if (rootMotion.stripY) {
        translation.y = node.bindTranslation.y;
    }
    if (rootMotion.stripRotation) {
        rotation = node.bindRotation;
    }
}

math::Matrix4 SampleNodeLocal(const asset::SkeletonNode& node,
                              const asset::AnimationClip& clip,
                              double ticks,
                              const ResolvedRootMotion& rootMotion)
{
    const auto* track = FindTrack(clip, node.name);
    if (!track) {
        return node.localBindTransform;
    }

    math::Vector3 translation = SampleVectorKeys(
        track->positions, ticks, node.bindTranslation, track->interp);
    math::Quaternion rotation = SampleQuaternionKeys(
        track->rotations, ticks, node.bindRotation, track->interp);
    if (rootMotion.HasTrack() && track == &clip.tracks[rootMotion.trackIndex]) {
        StripRootMotionFromPose(node, rootMotion, translation, rotation);
    }
    const math::Vector3 scale = SampleVectorKeys(track->scales, ticks, node.bindScale, track->interp);
    return math::Matrix4::TRS(translation, rotation, scale);
}

NodeLocalPose SampleNodeLocalPose(const asset::SkeletonNode& node,
                                  const asset::AnimationClip& clip,
                                  double ticks,
                                  const ResolvedRootMotion& rootMotion,
                                  const asset::NodeAnimationTrack* track)
{
    if (!track) {
        return {
            node.bindTranslation,
            node.bindRotation,
            node.bindScale
        };
    }

    math::Vector3 translation = SampleVectorKeys(
        track->positions, ticks, node.bindTranslation, track->interp);
    math::Quaternion rotation = SampleQuaternionKeys(
        track->rotations, ticks, node.bindRotation, track->interp);
    if (rootMotion.HasTrack() && track == &clip.tracks[rootMotion.trackIndex]) {
        StripRootMotionFromPose(node, rootMotion, translation, rotation);
    }
    return { translation, rotation,
             SampleVectorKeys(track->scales, ticks, node.bindScale, track->interp) };
}

NodeLocalPose SampleNodeLocalPose(const asset::SkeletonNode& node,
                                  const asset::AnimationClip& clip,
                                  double ticks,
                                  const ResolvedRootMotion& rootMotion)
{
    return SampleNodeLocalPose(node, clip, ticks, rootMotion, FindTrack(clip, node.name));
}

void ApplyAnimatedPoseToBones(Scene& scene,
                              const asset::Skeleton& skeleton,
                              const asset::AnimationClip& clip,
                              double ticks,
                              SkinnedMeshRenderer& smr,
                              const ResolvedRootMotion& rootMotion)
{
    for (size_t i = 0; i < skeleton.nodes.size(); ++i) {
        if (i >= smr.nodeEntities.size()) {
            continue;
        }
        GameObject* boneObject = scene.GetGameObject(smr.nodeEntities[i]);
        if (!boneObject) {
            continue;
        }

        const NodeLocalPose pose =
            SampleNodeLocalPose(skeleton.nodes[i], clip, ticks, rootMotion);
        boneObject->transform.position = pose.translation;
        boneObject->transform.rotation = pose.rotation;
        boneObject->transform.scale = pose.scale;
    }
}

/// @brief GameObject を介さずにノード階層を再帰評価し、パレットとノード global を埋める。
void EvaluateNode(const asset::Skeleton& skeleton,
                  const asset::AnimationClip& clip,
                  int nodeIndex,
                  const math::Matrix4& parentGlobal,
                  double ticks,
                  std::vector<math::Matrix4>& palette,
                  std::vector<math::Matrix4>& nodeGlobals,
                  const ResolvedRootMotion& rootMotion)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(skeleton.nodes.size())) {
        return;
    }
    const auto& node = skeleton.nodes[static_cast<size_t>(nodeIndex)];
    const math::Matrix4 local = SampleNodeLocal(node, clip, ticks, rootMotion);
    const math::Matrix4 global = parentGlobal * local;

    if (nodeIndex < static_cast<int>(nodeGlobals.size())) {
        nodeGlobals[static_cast<size_t>(nodeIndex)] = global;
    }

    if (node.boneIndex >= 0 &&
        node.boneIndex < static_cast<int>(palette.size()) &&
        node.boneIndex < static_cast<int>(skeleton.bones.size())) {
        const auto& bone = skeleton.bones[static_cast<size_t>(node.boneIndex)];
        palette[static_cast<size_t>(node.boneIndex)] =
            skeleton.rootInverseTransform * global * bone.offsetMatrix;
    }

    for (int child : node.children) {
        EvaluateNode(skeleton, clip, child, global, ticks, palette, nodeGlobals, rootMotion);
    }
}

} // namespace

/// @brief 現在の骨位置から、カリング用の球を owner ローカル空間で組み直す。
/// @note バインドポーズ由来の球だと、骨を大きく動かす構成で球だけ取り残されて明滅する。
/// @note 肉の厚みは Renderer ごとに違うので足さない。読む側 (ComputeSkinnedWorldBounds) が足す。
void UpdateSkinnedBounds(AnimatorComponent& animator, const asset::Skeleton& skeleton)
{
    if (animator.boneBake.active) {
        animator.skinnedBoundsCenter = math::Vector3::ZERO;
        animator.skinnedBoundsRadius = animator.boneBake.radius;
        return;
    }
    UpdateSkinnedPoseBounds(animator, skeleton);
}

/// @brief スケルトンのリファレンスポーズを boneMatrices と定数バッファへ送る。
/// @param[in] skeleton nullptr (スケルトン未解決) のときだけ単位行列を送る。
/// @note 単位行列は正しい無アニメ状態ではない。Blender 製 FBX はアーマチュアが -90°X を担うので 90° 倒れる。
/// @note boneMatrices は IKSystem / MeshTrailRenderPass / ParticlePass / AnimatorDebugPass も読むので CPU 側も揃える。
void UploadBindPose(AnimatorComponent& animator,
                    renderer::ResourceManager& resources,
                    const asset::Skeleton* skeleton)
{
    animator.skinnedBoundsRadius = 0.0f;
    animator.boneMatrices.clear();
    SkinningCB cb{};
    for (int i = 0; i < asset::MAX_SKINNING_BONES; ++i) {
        cb.boneMatrices[i] = math::Matrix4::Identity();
    }

    if (skeleton && !skeleton->referencePose.empty()) {
        const size_t boneCount = (std::min)(skeleton->referencePose.size(),
                                            static_cast<size_t>(asset::MAX_SKINNING_BONES));
        animator.boneMatrices.assign(skeleton->referencePose.begin(),
                                     skeleton->referencePose.begin()
                                         + static_cast<std::ptrdiff_t>(boneCount));
        for (size_t i = 0; i < boneCount; ++i) {
            cb.boneMatrices[i] = skeleton->referencePose[i];
        }
    }

    // 既存 API の呼び出し回数と引数のバイト数だけを数え、GPU 転送量は推定しない。
    if (auto* row = CurrentAnimationWorkRow()) {
        ++row->bindPaletteUpdateCalls;
        row->bindPaletteApiBytes += sizeof(SkinningCB);
    }
    BoneCbBatch::BeforeBoneHierarchy(resources);
    resources.Update(animator.skinningBuffer.Get(), &cb, sizeof(SkinningCB));
}

/// @brief 現在の boneMatrices を前フレームのパレットとして確定させる。
/// @pre ポーズを上書きする直前に、1 フレーム 1 回だけ呼ぶ。
void SnapshotPreviousBonePalette(AnimatorComponent& animator,
                                 renderer::ResourceManager& resources)
{
    if(auto* observation=CurrentAnimationActorRow()) {
        observation->snapshotObserved = true;
        observation->previousValidBeforeSnapshot = animator.prevBoneMatricesValid;
        observation->currentCountBeforeSnapshot = animator.boneMatrices.size();
        observation->previousCountBeforeSnapshot = animator.prevBoneMatrices.size();
        observation->key.previousHandleId = animator.prevSkinningBuffer.Get().id;
        observation->key.previousHandleGeneration = animator.prevSkinningBuffer.Get().gen;
    }
    auto& bake = animator.boneBake;
    bake.previousPoseValid = bake.active && bake.source && !bake.invalidateHistory;
    bake.previous = bake.previousPoseValid
        ? BoneBakePoseState{bake.source, bake.target, bake.frame, bake.targetFrame, bake.blendWeight} : BoneBakePoseState{};
    bake.gpuPalette = {};
    bake.gpuPreviousPalette = {};
    bake.gpuFrame = UINT64_MAX;
    bake.gpuReady &= bake.gpuOwner == resources.GetInstanceId() && bake.gpuEpoch.IsCurrent(resources);
    bake.previousCpuDeferred = bake.cpuDeferred;
    if (bake.cpuDeferred) {
        animator.prevBoneMatricesValid = bake.previousPoseValid;
        return;
    }
    if (animator.boneMatrices.empty() || !animator.prevSkinningBuffer.IsValid()) {
        animator.prevBoneMatricesValid = false;
        return;
    }

    if(auto* observation=CurrentAnimationActorRow()) {
        static_assert(asset::MAX_SKINNING_BONES==128);
        observation->snapshotObserved = true;
        observation->snapshotGuardPassed = true;
        observation->previousValidBeforeSnapshot=animator.prevBoneMatricesValid;
        observation->currentCountBeforeSnapshot=animator.boneMatrices.size();
        observation->previousCountBeforeSnapshot=animator.prevBoneMatrices.size();
        observation->key.previousHandleId=animator.prevSkinningBuffer.Get().id;
        observation->key.previousHandleGeneration=animator.prevSkinningBuffer.Get().gen;
        observation->currentClampedCount=static_cast<uint32_t>((std::min)(animator.boneMatrices.size(),size_t{128}));
        observation->previousClampedCount=static_cast<uint32_t>((std::min)(animator.prevBoneMatrices.size(),size_t{128}));
        if(animator.prevBoneMatricesValid) {
            const auto equality=animation_actor_detail::CompareEffectivePalettes(animator.boneMatrices,animator.prevBoneMatrices);
            observation->desiredEqualityAvailable = true;
            observation->desiredEqual = equality.equal;
            observation->compareArgumentBytes=equality.compareArgumentBytes;
        }
    }
    AnimationWorkScope previousCbWork(AnimationWorkPart::PREVIOUS_CB);
    animator.prevBoneMatrices = animator.boneMatrices;

    if (auto* row = CurrentAnimationWorkRow()) {
        ++row->previousPaletteUpdateCalls;
        row->previousPaletteApiBytes += asset::MAX_SKINNING_BONES * sizeof(math::Matrix4);
    }
    BoneCbBatch::UpdatePalette(resources,animator.prevSkinningBuffer,animator.prevBoneMatrices);
    animator.prevBoneMatricesValid = true;
}

/// @brief 加重クリップ集合からノード 1 つのローカル姿勢を合成する。位置・スケールは線形、回転は逐次 Slerp。
/// @return 有効なクリップが無ければバインド姿勢。
NodeLocalPose BlendNodePose(const asset::SkeletonNode& node,
                            const std::vector<WeightedClip>& clips,
                            const std::vector<NodeTrackBinding>* bindings, size_t nodeIndex)
{
    NodeLocalPose blended{};
    blended.translation = math::Vector3::ZERO;
    blended.scale = math::Vector3::ZERO;
    bool hasRotation = false;
    float accumulatedRotationWeight = 0.0f;

    for (size_t clipIndex = 0; clipIndex < clips.size(); ++clipIndex) {
        const auto& weighted = clips[clipIndex];
        if (!weighted.clip || weighted.weight <= math::EPSILON) {
            continue;
        }
        const auto* track = bindings ? (*bindings)[clipIndex].Resolve(*weighted.clip, nodeIndex)
                                     : FindTrack(*weighted.clip, node.name);
        const NodeLocalPose pose = SampleNodeLocalPose(
            node, *weighted.clip, weighted.ticks, weighted.rootMotion, track);
        blended.translation += pose.translation * weighted.weight;
        blended.scale += pose.scale * weighted.weight;
        if (!hasRotation) {
            blended.rotation = pose.rotation;
            accumulatedRotationWeight = weighted.weight;
            hasRotation = true;
        } else {
            const float total = accumulatedRotationWeight + weighted.weight;
            const float t = total > math::EPSILON ? weighted.weight / total : 0.0f;
            blended.rotation =
                math::Quaternion::Slerp(blended.rotation, pose.rotation, t).Normalized();
            accumulatedRotationWeight = total;
        }
    }
    if (!hasRotation) {
        blended.translation = node.bindTranslation;
        blended.rotation = node.bindRotation;
        blended.scale = node.bindScale;
    }
    return blended;
}

void EvaluateNBlendedNodeRecursive(const asset::Skeleton& skeleton,
                                   const std::vector<WeightedClip>& clips,
                                   int nodeIndex,
                                   const math::Matrix4& parentGlobal,
                                   std::vector<math::Matrix4>& palette,
                                   std::vector<math::Matrix4>& nodeGlobals,
                                   std::vector<uint8_t>& visited,
                                   BlendedLocalPoseWorkspace& localPoses, AnimationWorkRow* observation)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(skeleton.nodes.size())) {
        return;
    }
    // 壊れたキャッシュの循環参照でフレームが返らなくならないよう、各ノードは一度だけ処理する。
    if (visited[static_cast<size_t>(nodeIndex)] != 0) {
        return;
    }
    visited[static_cast<size_t>(nodeIndex)] = 1;
    const auto& node = skeleton.nodes[static_cast<size_t>(nodeIndex)];
    const NodeLocalPose blended =
        localPoses.Sample(static_cast<size_t>(nodeIndex), node, clips);
    const math::Matrix4 global =
        parentGlobal * math::Matrix4::TRS(
            blended.translation, blended.rotation, blended.scale);

    if (nodeIndex < static_cast<int>(nodeGlobals.size())) {
        nodeGlobals[static_cast<size_t>(nodeIndex)] = global;
    }
    if (node.boneIndex >= 0 &&
        node.boneIndex < static_cast<int>(palette.size()) &&
        node.boneIndex < static_cast<int>(skeleton.bones.size())) {
        const auto& bone = skeleton.bones[static_cast<size_t>(node.boneIndex)];
        palette[static_cast<size_t>(node.boneIndex)] =
            skeleton.rootInverseTransform * global * bone.offsetMatrix;
        // 実際に計算して書き込んだ有効な FK だけを数え、ボーン数・容量による代用や追加走査を避ける。
        if (observation) {
            ++observation->legacyEvaluatedBoneWrites;
        }
    }
    for (int child : node.children) {
        EvaluateNBlendedNodeRecursive(
            skeleton, clips, child, global, palette, nodeGlobals, visited, localPoses, observation);
    }
}

void ApplyNBlendedPoseToBones(Scene& scene,
                              const asset::Skeleton& skeleton,
                              const std::vector<WeightedClip>& clips,
                              SkinnedMeshRenderer& smr,
                              const asset::AvatarMaskAsset* baseMask,
                              BlendedLocalPoseWorkspace& localPoses)
{
    for (size_t i = 0; i < skeleton.nodes.size(); ++i) {
        if (i >= smr.nodeEntities.size()) {
            continue;
        }
        GameObject* boneObject = scene.GetGameObject(smr.nodeEntities[i]);
        if (!boneObject) {
            continue;
        }
        const asset::SkeletonNode& node = skeleton.nodes[i];
        const NodeLocalPose pose = localPoses.Sample(i, node, clips);

        // マスク重み 1 未満はバインド姿勢へ寄せる。前フレーム姿勢を残すと上位レイヤーが weight 0 になった瞬間に固まる。
        float weight = 1.0f;
        if (baseMask != nullptr) {
            const std::string path = asset::BuildSkeletonNodePath(
                skeleton, static_cast<int>(i));
            weight = asset::EvaluateAvatarMaskWeight(*baseMask, path, node.name);
        }

        if (weight >= 1.0f - math::EPSILON) {
            boneObject->transform.position = pose.translation;
            boneObject->transform.rotation = pose.rotation;
            boneObject->transform.scale = pose.scale;
        } else {
            boneObject->transform.position =
                math::Vector3::Lerp(node.bindTranslation, pose.translation, weight);
            boneObject->transform.rotation =
                math::Quaternion::Slerp(node.bindRotation, pose.rotation, weight).Normalized();
            boneObject->transform.scale =
                math::Vector3::Lerp(node.bindScale, pose.scale, weight);
        }
    }
}

} // namespace animator_system_detail
} // namespace fbzz::scene
