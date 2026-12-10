/// @file    RagdollSystem.cpp
/// @brief   スケルトンと XPBD 関節体の橋渡し。捕獲・駆動・ブレンド・書き戻し
/// @author  Hasegawa Jin
/// @date    2026-09-01
/// @note 物理は RagdollRig / XPBDSolver に任せ、骨格と剛体の姿勢変換だけを担う。
#include <Engine/Scene/Systems/Physics/RagdollSystem.hpp>
#include "../Animation/BonePoseHelpers.hpp"

#include "Engine/Core/Scheduler/SystemContext.hpp"
#include "Engine/Scene/Systems/Animation/SpringBoneSystem.hpp"
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Ragdoll/RagdollControls.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Ragdoll/RagdollPlayback.hpp>
#include <Engine/Scene/Ragdoll/RagdollPose.hpp>
#include <Engine/Scene/Animation/SkinnedPoseBounds.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::scene {

namespace {

struct SkinningCB {
    math::Matrix4 boneMatrices[asset::MAX_SKINNING_BONES];
};

int FindNode(const asset::Skeleton& skeleton, const std::string& boneName)
{
    if (boneName.empty()) {
        return skeleton.rootNodeIndex;
    }
    if (const auto exact = skeleton.nodeMap.find(boneName); exact != skeleton.nodeMap.end()) {
        return exact->second;
    }
    for (std::size_t i = 0; i < skeleton.nodes.size(); ++i) {
        if (bone_pose_detail::CanonicalBoneName(skeleton.nodes[i].name) == boneName) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void UploadBoneMatrices(AnimatorComponent& animator, renderer::ResourceManager& resources)
{
    FBZZ_PROFILE_SCOPE("RagdollSystem::UploadSkinning");
    SkinningCB cb{};
    for (int i = 0; i < asset::MAX_SKINNING_BONES; ++i) {
        cb.boneMatrices[i] = math::Matrix4::Identity();
    }
    for (std::size_t i = 0; i < std::min(animator.boneMatrices.size(),
                                       static_cast<std::size_t>(asset::MAX_SKINNING_BONES)); ++i) {
        cb.boneMatrices[i] = animator.boneMatrices[i];
    }
    resources.Update(animator.skinningBuffer.Get(), &cb, sizeof(SkinningCB));
}

/// @note 行優先、平行移動は 4 列目。
void DecomposeAffine(const math::Matrix4& matrix,
                     math::Vector3& outPosition, math::Quaternion& outRotation)
{
    outPosition = { matrix.m[0][3], matrix.m[1][3], matrix.m[2][3] };

    math::Matrix4 rotation = math::Matrix4::Identity();
    for (int column = 0; column < 3; ++column) {
        const math::Vector3 basis{
            matrix.m[0][column], matrix.m[1][column], matrix.m[2][column]
        };
        const float length = basis.Length();
        const float inverse = length > math::EPSILON ? 1.0f / length : 0.0f;
        for (int row = 0; row < 3; ++row) {
            rotation.m[row][column] = matrix.m[row][column] * inverse;
        }
    }
    outRotation = math::Quaternion::FromMatrix4(rotation).Normalized();
}

/// 骨の木を作るときの入力。
struct BoneTreeInput {
    const asset::Skeleton& skeleton; ///< 対象のスケルトン。
    const RagdollProfile& profile; ///< 除外する骨を判定するプロファイル。
    int maxDepth; ///< 根からの最大の深さ。0 以下は無制限。
    const std::vector<bool>& excluded; ///< 除外する節の印。
};

/// @note RagdollRig が剛体を持たない骨を親から埋めるため、親が必ず子より先に来る順を保つ。
/// @param[in,out] claimed 複数の根で同じ骨へ二重に剛体を作り、競合する姿勢を書き戻すことを防ぐ。
void AppendBoneTree(RagdollRuntime& runtime,
                    const BoneTreeInput& tree,
                    int rootNode,
                    std::vector<bool>& claimed)
{
    const asset::Skeleton& skeleton = tree.skeleton;
    const RagdollProfile& profile = tree.profile;
    const int maxDepth = tree.maxDepth;
    const std::vector<bool>& excluded = tree.excluded;
    if (rootNode < 0 || rootNode >= static_cast<int>(skeleton.nodes.size())) {
        return;
    }
    if (claimed[static_cast<std::size_t>(rootNode)]) {
        return;
    }

    struct Pending {
        int node;
        int parent;
        int depth;
    };
    std::vector<Pending> queue;
    queue.push_back({ rootNode, -1, 0 });

    for (std::size_t head = 0; head < queue.size(); ++head) {
        const Pending current = queue[head];
        if (current.node < 0 || current.node >= static_cast<int>(skeleton.nodes.size())) {
            continue;
        }
        if (claimed[static_cast<std::size_t>(current.node)] || excluded[static_cast<std::size_t>(current.node)]) {
            continue;
        }
        claimed[static_cast<std::size_t>(current.node)] = true;

        RagdollBonePose bone;
        bone.parent = current.parent;
        bone.name   = bone_pose_detail::CanonicalBoneName(skeleton.nodes[static_cast<std::size_t>(current.node)].name);
        const int index = static_cast<int>(runtime.bones.size());
        runtime.bones.push_back(std::move(bone));
        runtime.boneNodes.push_back(current.node);

        const bool depthReached = maxDepth > 0 && current.depth + 1 >= maxDepth;
        if (depthReached) {
            continue;
        }

        for (int child : skeleton.nodes[static_cast<std::size_t>(current.node)].children) {
            if (child < 0 || child >= static_cast<int>(skeleton.nodes.size())) {
                continue;
            }
            // 除外する枝は骨ごと切り、親のカプセルが指へ向かう短い節になることも防ぐ。
            if (profile.IsExcluded(
                    bone_pose_detail::CanonicalBoneName(skeleton.nodes[static_cast<std::size_t>(child)].name))) {
                continue;
            }
            queue.push_back({ child, index, current.depth + 1 });
        }
    }
}

/// @note RagdollRig は複数の根を個別に繋ぎ止めるため、全体を一つのリグで解き、接触探索も一度で済ませる。
void BuildBoneList(RagdollComponent& ragdoll,
                   const asset::Skeleton& skeleton,
                   const RagdollProfile& profile)
{
    RagdollRuntime& runtime = ragdoll.runtime;
    runtime.bones.clear();
    runtime.boneNodes.clear();
    runtime.boneScales.clear();

    std::vector<bool> claimed(skeleton.nodes.size(), false);
    std::vector<bool> excluded(skeleton.nodes.size(), false);
    for (const auto& name : ragdoll.excludedRootBones) {
        if (name.empty()) {
            continue;
        }
        const int node = FindNode(skeleton, name);
        if (node < 0 || node >= static_cast<int>(skeleton.nodes.size())) {
            FBZZ_LOG_WARN("RagdollSystem: excluded bone '%s' not found", name.c_str());
            continue;
        }
        std::vector<int> pending{ node };
        while (!pending.empty()) {
            const int current = pending.back();
            pending.pop_back();
            if (current < 0 || current >= static_cast<int>(skeleton.nodes.size())) {
                continue;
            }
            const auto index = static_cast<std::size_t>(current);
            if (excluded[index]) {
                continue;
            }
            excluded[index] = true;
            for (const int child : skeleton.nodes[index].children) {
                pending.push_back(child);
            }
        }
    }
    const BoneTreeInput tree{skeleton, profile, ragdoll.maxDepth, excluded};
    AppendBoneTree(runtime, tree, FindNode(skeleton, ragdoll.rootBoneName), claimed);
    for (const std::string& extra : ragdoll.extraRootBones) {
        if (extra.empty()) {
            continue;
        }
        AppendBoneTree(runtime, tree, FindNode(skeleton, extra), claimed);
    }

    runtime.boneScales.assign(runtime.bones.size(), math::Vector3::ONE);
}

/// @note スケルトン空間のバインド姿勢を親から子の順で確定する。
std::vector<math::Matrix4> BuildBindGlobals(const asset::Skeleton& skeleton)
{
    std::vector<math::Matrix4> globals(skeleton.nodes.size(), math::Matrix4::Identity());
    if (skeleton.rootNodeIndex < 0) {
        return globals;
    }

    std::vector<int> stack{ skeleton.rootNodeIndex };
    while (!stack.empty()) {
        const int node = stack.back();
        stack.pop_back();
        if (node < 0 || node >= static_cast<int>(skeleton.nodes.size())) {
            continue;
        }

        const asset::SkeletonNode& entry = skeleton.nodes[static_cast<std::size_t>(node)];
        globals[static_cast<std::size_t>(node)] =
            entry.parentIndex >= 0
                ? globals[static_cast<std::size_t>(entry.parentIndex)] * entry.localBindTransform
                : entry.localBindTransform;

        for (int child : entry.children) {
            stack.push_back(child);
        }
    }
    return globals;
}

/// @note 関節可動域の基準が起動フレームに依存しないよう、バインドポーズで剛体と関節を組む。
std::vector<RagdollBonePose> BuildBindPose(const RagdollRuntime&  runtime,
                                           const asset::Skeleton& skeleton,
                                           const math::Matrix4&   ownerWorld)
{
    const std::vector<math::Matrix4> globals = BuildBindGlobals(skeleton);
    const math::Matrix4 toWorld = ownerWorld * skeleton.rootInverseTransform;

    std::vector<RagdollBonePose> pose = runtime.bones;
    for (std::size_t i = 0; i < pose.size(); ++i) {
        const int node = runtime.boneNodes[i];
        if (node < 0 || node >= static_cast<int>(globals.size())) {
            continue;
        }
        const auto matrix = toWorld * globals[static_cast<std::size_t>(node)];
        DecomposeAffine(matrix, pose[i].position, pose[i].rotation);
        pose[i].scale = {
            math::Vector3{matrix.m[0][0],matrix.m[1][0],matrix.m[2][0]}.Length(),
            math::Vector3{matrix.m[0][1],matrix.m[1][1],matrix.m[2][1]}.Length(),
            math::Vector3{matrix.m[0][2],matrix.m[1][2],matrix.m[2][2]}.Length()};
    }
    return pose;
}

/// @note このフレームの FK/IK/揺れ込みの姿勢が、捕獲元・サーボ目標・ブレンド先を兼ねる。
bool SampleFkPose(RagdollRuntime& runtime, Scene& scene, const SkinnedMeshRenderer& smr)
{
    for (std::size_t i = 0; i < runtime.bones.size(); ++i) {
        GameObject* bone = bone_pose_detail::BoneObject(scene, smr, runtime.boneNodes[i]);
        if (!bone) {
            return false;
        }
        runtime.bones[i].position = bone->transform.worldPosition;
        runtime.bones[i].rotation = bone->transform.worldRotation;
        runtime.bones[i].scale = bone->transform.worldScale;
        runtime.boneScales[i]     = bone->transform.worldScale;
    }
    return true;
}

/// @note 骨の並びが変わるとカプセルも関節も変わるため再構築する。
/// @note 構築失敗だけでは再試行せず、設定が変わるまで結果と RagdollStatus を保持する。
bool NeedsRebuild(const RagdollComponent& ragdoll, const asset::Skeleton& skeleton,
                  const math::Vector3& scale)
{
    const RagdollRuntime& runtime = ragdoll.runtime;
    return !runtime.rig
        || runtime.builtDefinitionRevision != runtime.definitionRevision
        || runtime.builtSkeleton   != &skeleton
        || runtime.builtNodeCount != skeleton.nodes.size()
        || (runtime.builtScale - scale).LengthSq() > 1.0e-8f
        || runtime.builtRoot       != ragdoll.rootBoneName
        || runtime.builtExtraRoots != ragdoll.extraRootBones
        || runtime.builtMaxDepth   != ragdoll.maxDepth
        || runtime.builtProfile    != ragdoll.profile
        || runtime.builtExcludedRoots != ragdoll.excludedRootBones;
}

void AdvanceRecovery(RagdollComponent& ragdoll, float dt)
{
    if (ragdoll.mode != RagdollMode::Active || ragdoll.recoveryRemaining <= 0.0f) {
        ragdoll.recoveryRemaining = 0.0f;
        ragdoll.muscleScale       = 1.0f;
        return;
    }

    ragdoll.recoveryRemaining -= dt;
    if (ragdoll.recoveryRemaining <= 0.0f) {
        ragdoll.recoveryRemaining = 0.0f;
        ragdoll.muscleScale       = 1.0f;
        return;
    }

    const float total = std::max(ragdoll.recoverySeconds, math::EPSILON);
    ragdoll.muscleScale = math::Lerp(1.0f, 1.0f - math::Clamp01(ragdoll.impactSlack),
                                     math::Clamp01(ragdoll.recoveryRemaining / total));
}

/// @note 通常コライダーはラグドール中も World に残るため、自分自身との押し合いを除外する。
void CollectOwnColliders(GameObject& object, std::vector<const physics::Collider*>& out)
{
    const auto push = [&out](const ColliderComponent* component) {
        if (component && component->collider) {
            out.push_back(component->collider.get());
        }
    };
    push(object.GetComponent<AabbColliderComponent>());
    push(object.GetComponent<BoxColliderComponent>());
    push(object.GetComponent<SphereColliderComponent>());
    push(object.GetComponent<CapsuleColliderComponent>());
    push(object.GetComponent<CylinderColliderComponent>());
    push(object.GetComponent<MeshColliderComponent>());
    push(object.GetComponent<ConvexHullColliderComponent>());
    push(object.GetComponent<TerrainColliderComponent>());

    for (int i = 0, count = object.GetChildCount(); i < count; ++i)
        if (GameObject* child = object.GetChild(i)) {
            CollectOwnColliders(*child, out);
        }
}

/// @note 床とサーボが押し合う振動を防ぐため、オーナーの足元と目標姿勢の最下点の低い方を採る。
float GroundHeightFor(const RagdollComponent& ragdoll, const GameObject& owner)
{
    const float ownerFloor = owner.transform.worldPosition.y + ragdoll.groundOffset;
    return std::min(ownerFloor,
                    ragdoll.runtime.rig->LowestContactHeight(ragdoll.runtime.bones));
}


/// 1 体の Ragdoll を更新する間の参照。
struct RagdollTarget {
    SystemContext& ctx; ///< 更新の入力。
    Scene& scene; ///< 対象の Scene。
    GameObject& go; ///< Ragdoll を持つ GameObject。
    RagdollComponent& ragdoll; ///< Ragdoll のコンポーネント。
    AnimatorComponent& animator; ///< 骨姿勢の書き戻し先。
    SkinnedMeshRenderer& smr; ///< 骨の GameObject を引くレンダラー。
    const asset::Skeleton& skeleton; ///< 対象のスケルトン。
};

/// Rig が解いた骨ごとの姿勢。フレームをまたいで容量を再利用する。
struct SolvedPose {
    std::vector<math::Vector3> positions; ///< 骨ごとのワールド位置。
    std::vector<math::Quaternion> rotations; ///< 骨ごとのワールド回転。
};

/// @brief Rig があれば操作入力をすべて解放する。
void ReleaseRigControls(RagdollComponent& ragdoll)
{
    if (ragdoll.runtime.rig) {
        ragdoll.runtime.rig->Controls().ReleaseAll();
    }
}

/// @brief 停止中 (無効化・編集中で未実行) の Ragdoll の状態を初期化する。
void ResetStoppedRagdoll(RagdollComponent& ragdoll)
{
    ragdoll.runtimeStatus = ragdoll.enabled
        ? RagdollStatus::NotPlaying
        : RagdollStatus::Disabled;
    ragdoll.runtimeBodyCount  = 0;
    ragdoll.runtimeJointCount = 0;
    ragdoll.runtimeSaturated  = 0;
    ragdoll.runtimeLimited    = 0;
    ragdoll.runtimeContacts   = 0;
    ragdoll.phase  = RagdollPhase::Idle;
    ragdoll.mode   = RagdollMode::Passive;
    ragdoll.weight = 0.0f;
    ragdoll.pendingImpulses.clear();
    ragdoll.beginRequested  = false;
    ragdoll.endRequested    = false;
    ragdoll.activeRequested = false;
    ragdoll.startTriggered  = false;
    ragdoll.runtime.remainingTime = 0.0;
}

/// @brief 無効なオブジェクト、停止中の Ragdoll、Pause 中は状態を保って更新を飛ばす。
/// @note Pause は最終姿勢・駆動履歴・未処理命令を保持し、再開後の固定更新で消費する。
/// @return 今フレームの更新を飛ばすなら true。
bool SkipInactiveRagdoll(const SystemContext& ctx, const GameObject& go, RagdollComponent& ragdoll)
{
    if (!go.activeInHierarchy()) {
        ReleaseRigControls(ragdoll);
        return true;
    }
    if (!ragdoll.enabled || (!ctx.playing && !ragdoll.simulateInEditor)) {
        ReleaseRigControls(ragdoll);
        ResetStoppedRagdoll(ragdoll);
        return true;
    }
    return ctx.playing && !ctx.simulating;
}

/// @brief activateOnStart の Ragdoll は、最初の更新で開始要求を立てる。
void RequestBeginOnStart(RagdollComponent& ragdoll)
{
    if (ragdoll.phase == RagdollPhase::Idle && ragdoll.activateOnStart &&
        !ragdoll.startTriggered && !ragdoll.beginRequested) {
        ragdoll.beginRequested    = true;
        ragdoll.activeRequested   = true;
        ragdoll.holdRemaining     = 0.0f;
        ragdoll.activationWeight  = 1.0f;
        ragdoll.activationGravity = 1.0f;
    }
}

/// @brief 止まっているあいだは骨を 1 本も触らない。Animator が書いた姿勢がそのまま残る。
/// @return 今フレームの更新を飛ばすなら true。
bool SkipIdleRagdoll(RagdollComponent& ragdoll)
{
    if (!(ragdoll.phase == RagdollPhase::Idle && !ragdoll.beginRequested)) {
        return false;
    }
    ReleaseRigControls(ragdoll);
    ragdoll.runtimeStatus    = RagdollStatus::Idle;
    ragdoll.runtimeDeviation = 0.0f;
    ragdoll.runtimeSaturated = 0;
    ragdoll.runtimeLimited   = 0;
    ragdoll.runtimeContacts  = 0;
    ragdoll.pendingImpulses.clear();
    ragdoll.endRequested = false;
    return true;
}

/// @brief 物理アセットを読み直し、署名が変わったときだけ定義と世代を更新する。
void ReloadRagdollDefinition(RagdollComponent& ragdoll, int assetGeneration)
{
    RagdollRuntime& runtime = ragdoll.runtime;
    runtime.loadedReference = ragdoll.physicsAssetPath;
    runtime.loadedAssetGeneration = assetGeneration;
    if (ragdoll.physicsAssetPath.empty()) {
        if (runtime.definitionValid) {
            ++runtime.definitionRevision;
        }
        runtime.definitionValid = false;
        return;
    }
    RagdollDefinition candidate;
    std::string error;
    if (LoadRagdollDefinition(ragdoll.physicsAssetPath,candidate,&error)) {
        if (!runtime.definitionValid || candidate.signature != runtime.definition.signature) {
            runtime.definition = std::move(candidate);
            runtime.definitionValid = true;
            ++runtime.definitionRevision;
        }
    } else FBZZ_LOG_WARN("Ragdoll physics asset: %s",error.c_str());
}

/// @brief 物理アセットの参照または世代が変わったら読み直す。アセットが指定されているのに無効なら状態を記録して false。
bool SyncPhysicsDefinition(RagdollComponent& ragdoll)
{
    RagdollRuntime& runtime = ragdoll.runtime;
    const int assetGeneration = asset::AssetManager::GetAssetGeneration();
    if (runtime.loadedReference != ragdoll.physicsAssetPath || runtime.loadedAssetGeneration != assetGeneration) {
        ReloadRagdollDefinition(ragdoll, assetGeneration);
    }
    if (!ragdoll.physicsAssetPath.empty() && !runtime.definitionValid) {
        ragdoll.runtimeStatus = RagdollStatus::InvalidPhysicsAsset;
        return false;
    }
    return true;
}

/// @brief 可動域の fallback は見た目で判別しにくいため、再構築時だけ診断を出す。
void ReportUnmatchedBones(const GameObject& go, RagdollComponent& ragdoll)
{
    ragdoll.runtimeUnmatched =
        static_cast<int>(ragdoll.runtime.rig->UnmatchedBones().size());
    if (ragdoll.runtimeUnmatched <= 0) {
        return;
    }
    std::string names;
    for (const std::string& bone : ragdoll.runtime.rig->UnmatchedBones()) {
        if (!names.empty()) {
            names += ", ";
        }
        names += bone;
    }
    FBZZ_LOG_WARN("RagdollSystem: the profile for '%s' did not match %d "
                  "bone(s). Their range of motion falls back to a ball joint: %s",
                  go.name.c_str(), ragdoll.runtimeUnmatched, names.c_str());
}

/// @brief 骨の一覧・Rig・駆動設定を作り直し、構築時の設定を記録する。
void RebuildRig(const RagdollTarget& t)
{
    RagdollComponent& ragdoll = t.ragdoll;
    RagdollRuntime& runtime = ragdoll.runtime;
    RagdollProfile profile = ragdoll.ResolveProfile();
    if (runtime.definitionValid) {
        ApplyRagdollDefinition(runtime.definition,profile);
    }
    BuildBoneList(ragdoll, t.skeleton, profile);
    runtime.rig = std::make_unique<RagdollRig>();
    if (!runtime.bones.empty()) {
        runtime.rig->Build(
            BuildBindPose(runtime, t.skeleton, t.go.transform.GetWorldMatrix()), profile);
    }
    if (!runtime.driveProfile.empty()) {
        (void)runtime.rig->ApplyDriveProfile(runtime.driveProfile, 0.0f);
    }
    for (const auto& overrideDrive:runtime.driveOverrides) {
        (void)runtime.rig->SetBodyDrive(overrideDrive.bone,overrideDrive.settings);
    }
    runtime.builtDefinitionRevision = runtime.definitionRevision;
    runtime.builtSkeleton   = &t.skeleton;
    runtime.builtNodeCount = t.skeleton.nodes.size();
    runtime.builtScale = t.go.transform.worldScale;
    runtime.builtRoot       = ragdoll.rootBoneName;
    runtime.builtExtraRoots = ragdoll.extraRootBones;
    runtime.builtMaxDepth   = ragdoll.maxDepth;
    runtime.builtProfile    = ragdoll.profile;
    runtime.builtExcludedRoots = ragdoll.excludedRootBones;
    ReportUnmatchedBones(t.go, ragdoll);
}

/// @brief Rig が組めていることを確かめ、FK 姿勢をサンプルする。使えなければ状態を記録して false。
bool PrepareRigPose(const RagdollTarget& t)
{
    RagdollComponent& ragdoll = t.ragdoll;
    RagdollRuntime& runtime = ragdoll.runtime;
    if (!runtime.rig->IsBuilt()) {
        ragdoll.runtimeStatus     = RagdollStatus::NoParticles;
        ragdoll.runtimeBodyCount  = 0;
        ragdoll.runtimeJointCount = 0;
        return false;
    }
    if (!SampleFkPose(runtime, t.scene, t.smr)) {
        ragdoll.runtimeStatus  = RagdollStatus::NoBones;
        return false;
    }
    return true;
}

/// @brief Rig が無視するコライダー (自身の階層) と剛体を設定し直す。
/// @note 実行中はコライダーが増減しないため、起動時と再構築時だけ階層を辿って拾い直す。
void RefreshIgnoredColliders(RagdollRig& rig, GameObject& go)
{
    std::vector<const physics::Collider*> ignored;
    CollectOwnColliders(go, ignored);
    rig.SetIgnoredColliders(std::move(ignored));
    if (auto* rigidBody = go.GetComponent<RigidBodyComponent>()) {
        rig.SetIgnoredBody(rigidBody->rigidBody.get());
    }
}

/// @brief 開始要求の処理。BlendIn へ移り、目標と無視するコライダーを用意する。
/// @return 現在姿勢を捕獲したら true。
bool ProcessBeginRequest(const RagdollTarget& t, bool rebuilding, const RagdollOwnerPose& ownerPose)
{
    RagdollComponent& ragdoll = t.ragdoll;
    RagdollRuntime& runtime = ragdoll.runtime;
    RagdollRig& rig = *runtime.rig;
    bool capturedTargets = false;
    const bool needsCapture = rebuilding || ragdoll.phase == RagdollPhase::Idle;
    ragdoll.phaseStartWeight = ragdoll.phase == RagdollPhase::Idle
        ? 0.0f : math::Clamp01(ragdoll.weight);
    ragdoll.startTriggered = true;
    runtime.remainingTime = 0.0;
    ragdoll.beginRequested = false;
    ragdoll.endRequested   = false;
    ragdoll.mode = ragdoll.activeRequested ? RagdollMode::Active
                                           : RagdollMode::Passive;
    ragdoll.activeRequested   = false;
    ragdoll.muscleScale       = 1.0f;
    ragdoll.recoveryRemaining = 0.0f;
    ragdoll.phase             = RagdollPhase::BlendIn;
    ragdoll.phaseTimer        = 0.0f;
    ragdoll.weight            = ragdoll.phaseStartWeight;
    if (needsCapture) {
        rig.Capture(runtime.bones);
        capturedTargets = true;
    }
    rig.UpdateDriveTargets(runtime.bones,0.0f,&ownerPose);
    ragdoll.runtimeGround = GroundHeightFor(ragdoll, t.go);

    // 実行中はコライダーが増減しないため、起動時だけ階層を辿って拾い直す。
    RefreshIgnoredColliders(rig, t.go);
    return capturedTargets;
}

/// @brief 再構築後の捕獲と開始要求を処理し、現在姿勢を捕獲したかを返す。
bool CaptureTargets(const RagdollTarget& t, bool rebuilding, const RagdollOwnerPose& ownerPose)
{
    RagdollComponent& ragdoll = t.ragdoll;
    RagdollRuntime& runtime = ragdoll.runtime;
    bool capturedTargets = false;

    // 再構築で全体が再ブレンドしないよう、現在姿勢を捕獲して phase と重みは保つ。
    if (rebuilding && ragdoll.phase != RagdollPhase::Idle && !ragdoll.beginRequested) {
        RagdollRig& rig = *runtime.rig;
        rig.Capture(runtime.bones);
        capturedTargets = true;
        rig.UpdateDriveTargets(runtime.bones,0.0f,&ownerPose);
        RefreshIgnoredColliders(rig, t.go);
    }

    if (ragdoll.beginRequested) {
        capturedTargets = ProcessBeginRequest(t, rebuilding, ownerPose) || capturedTargets;
    }
    return capturedTargets;
}

/// @brief Active の床は現在の目標に追従し、Passive では崩れる途中の跳ねを防ぐため起動時の床を保つ。
void UpdateStandingTargets(const RagdollTarget& t, const RagdollOwnerPose& ownerPose, bool capturedTargets)
{
    RagdollComponent& ragdoll = t.ragdoll;
    RagdollRuntime& runtime = ragdoll.runtime;
    RagdollRig& rig = *runtime.rig;
    rig.SetStandingGuard(ragdoll.standingGuard, ragdoll.standingMaxDistance,
                         ragdoll.standingMaxDegrees * math::PI / 180.0f);
    if (ragdoll.mode == RagdollMode::Active || ragdoll.standingGuard) {
        // 再捕獲で目標時計を作り直しても、未消費の固定刻みの端数は捨てない。
        const float sampleDt = t.ctx.dt + (capturedTargets ? static_cast<float>(runtime.remainingTime) : 0.0f);
        rig.UpdateDriveTargets(runtime.bones,sampleDt,&ownerPose);
        ragdoll.runtimeGround = GroundHeightFor(ragdoll, t.go);
    }
}

/// @brief 力みに追従する繋ぎ止めとサーボの強さを Rig へ反映する。
/// @note 押された瞬間だけ胴が動くのは、この倍率が落ちるため。
void ApplyServoScale(RagdollRig& rig, const RagdollComponent& ragdoll)
{
    rig.SetRootAnchor(std::max(ragdoll.rootAnchor, 0.0f) *
                          math::Clamp01(ragdoll.muscleScale),
                      std::max(ragdoll.rootAnchorSag, 0.0f),
                      std::max(ragdoll.rootAnchorTilt, 0.0f));
    rig.SetDrive(ragdoll.mode == RagdollMode::Active,
                 std::max(ragdoll.driveScale, 0.0f) * math::Clamp01(ragdoll.muscleScale),
                 math::Clamp01(ragdoll.driveFalloff),
                 std::max(ragdoll.driveDamping, 0.0f));
}

/// @brief コンポーネントの設定 (刻み・抵抗・床・重力・可動域学習・繋ぎ止め・サーボ) を Rig へ反映する。
void ConfigureRigDynamics(RagdollRig& rig, const RagdollComponent& ragdoll)
{
    rig.SetSubsteps(ragdoll.substeps);
    rig.SetDrag(ragdoll.linearDrag, ragdoll.angularDrag);
    if (ragdoll.groundPlane) {
        rig.SetGround(ragdoll.runtimeGround, ragdoll.friction);
    }
    else {
        rig.DisableGround();
    }
    rig.SetGravity({ 0.0f,
                     -std::max(ragdoll.gravity, 0.0f) *
                         std::max(ragdoll.activationGravity, 0.0f),
                     0.0f });
    rig.SetLimitLearning(ragdoll.learnLimits,
                         std::max(ragdoll.limitMargin, 0.0f) * math::PI / 180.0f);
    ApplyServoScale(rig, ragdoll);
}

/// @brief 接触の設定を Rig へ反映する。
/// @note Active の環境接触は足の浮きを招くため設定に従い、クリップ近傍で新しい重なりがない自己衝突は保つ。
/// @see RagdollComponent::contactWhileActive
void ConfigureRigContacts(RagdollRig& rig, const RagdollComponent& ragdoll)
{
    const bool worldContacts =
        ragdoll.mode != RagdollMode::Active || ragdoll.contactWhileActive;

    RagdollContactSettings contacts;
    contacts.world    = ragdoll.contactWorld   && worldContacts;
    contacts.dynamic  = ragdoll.contactDynamic && worldContacts;
    contacts.self     = ragdoll.contactSelf;
    contacts.selfSkip = ragdoll.selfSkip;
    contacts.allowRest = ragdoll.allowRest;
    contacts.surface.staticFriction  = ragdoll.staticFriction < 0.0f ? ragdoll.friction : ragdoll.staticFriction;
    contacts.surface.dynamicFriction = ragdoll.friction;
    contacts.surface.restitution     = ragdoll.restitution;
    rig.SetContactSettings(contacts);
}

/// @brief 即座に戻る硬い反応を避けるため、衝撃時だけ力みを抜き recoverySeconds で戻す。
void ApplyImpactSlack(RagdollComponent& ragdoll)
{
    if (!ragdoll.pendingImpulses.empty() && ragdoll.mode == RagdollMode::Active) {
        ragdoll.muscleScale = std::min(ragdoll.muscleScale,
                                       1.0f - math::Clamp01(ragdoll.impactSlack));
        ragdoll.recoveryRemaining = std::max(ragdoll.recoverySeconds, 0.0f);
    }
}

/// @brief Rig の統計を記録し、状態を Running にする。
void RecordRigStats(const RagdollRig& rig, RagdollComponent& ragdoll)
{
    ragdoll.runtimeBodyCount  = rig.GetBodyCount();
    ragdoll.runtimeJointCount = rig.GetJointCount();
    ragdoll.runtimeSaturated  = rig.CountSaturatedJoints();
    ragdoll.runtimeLimited    = rig.CountLimitedJoints();
    ragdoll.runtimeContacts   = rig.GetContactCount();
    ragdoll.runtimeStatus     = RagdollStatus::Running;
}

/// @brief 溜まった衝撃を Rig へ適用して空にする。
void ApplyPendingImpulses(RagdollRig& rig, RagdollComponent& ragdoll)
{
    for (const RagdollImpulse& impulse : ragdoll.pendingImpulses) {
        rig.ApplyImpulse(impulse.origin, impulse.velocity, impulse.radius);
        rig.ApplyAngularVelocity(impulse.origin, impulse.angularVelocity, impulse.radius);
    }
    ragdoll.pendingImpulses.clear();
}

/// @brief 世界への参照を固定刻みごとに渡し、接触は Rig が各 substep の積分後に更新する。固定刻みを steps 回進める。
void StepRigFixed(const RagdollTarget& t, int steps)
{
    RagdollComponent& ragdoll = t.ragdoll;
    RagdollRig& rig = *ragdoll.runtime.rig;
    for (int step = 0; step < steps; ++step) {
        if (ragdoll.endRequested && ragdoll.phase != RagdollPhase::BlendOut) {
            BeginRagdollBlendOut(ragdoll);
        }
        AdvanceRecovery(ragdoll, RAGDOLL_FIXED_STEP);
        ApplyServoScale(rig, ragdoll);
        rig.RefreshContacts(&t.ctx.world);
        rig.Step(RAGDOLL_FIXED_STEP);
        rig.ApplyContactReactions();
        AdvanceRagdollPhase(ragdoll, RAGDOLL_FIXED_STEP);
        if (ragdoll.phase == RagdollPhase::Idle) {
            rig.Controls().ReleaseAll();
            ragdoll.runtime.remainingTime = 0.0;
            break;
        }
    }
}

/// @brief 支え切れないときは現在姿勢から崩し、再 Begin で衝撃を失わないようサーボだけを捨てる。
void CollapseIfUnsupported(RagdollComponent& ragdoll)
{
    if (ragdoll.mode == RagdollMode::Active && ragdoll.collapseDistance > 0.0f &&
        ragdoll.runtimeDeviation > ragdoll.collapseDistance) {
        ragdoll.mode              = RagdollMode::Passive;
        ragdoll.muscleScale       = 1.0f;
        ragdoll.recoveryRemaining = 0.0f;
    }
}

/// @brief Rig の姿勢を重みでブレンドし、選ばれた骨のノード行列を差し替えて、残りの子孫へ変化を伝える。
void BlendSolvedPoseIntoAnimator(const RagdollTarget& t, float weight, const math::Matrix4& ownerInv,
                                 SolvedPose& solved)
{
    RagdollRuntime& runtime = t.ragdoll.runtime;
    AnimatorComponent& animator = t.animator;
    const asset::Skeleton& skeleton = t.skeleton;
    const auto originalGlobals = animator.nodeGlobalTransforms;
    std::vector<bool> selected(skeleton.nodes.size(), false);
    BlendRagdollPose(runtime.bones, weight, t.ragdoll.standingGuard, solved.positions, solved.rotations);
    const auto rootTransform = math::Matrix4::Inverse(skeleton.rootInverseTransform);
    for (std::size_t i = 0; i < runtime.bones.size(); ++i) {
        const auto node = static_cast<std::size_t>(runtime.boneNodes[i]);
        selected[node] = true;
        animator.nodeGlobalTransforms[node] = rootTransform * ownerInv *
            math::Matrix4::TRS(solved.positions[i], solved.rotations[i], runtime.boneScales[i]);
    }
    PropagateRagdollDescendants(skeleton, originalGlobals, selected, animator.nodeGlobalTransforms);
}

/// @brief 全ノードのワールド姿勢を、根から順にボーンのオブジェクトへ反映する。
void CommitBoneObjects(const RagdollTarget& t, const math::Matrix4& ownerInv,
                       const std::vector<math::Vector3>& scales)
{
    const asset::Skeleton& skeleton = t.skeleton;
    const auto toWorld = t.go.transform.GetWorldMatrix() * skeleton.rootInverseTransform;
    std::vector<int> pending;
    for (std::size_t i = 0; i < skeleton.nodes.size(); ++i)
        if (skeleton.nodes[i].parentIndex < 0) {
            pending.push_back(static_cast<int>(i));
        }
    std::vector<bool> visited(skeleton.nodes.size(), false);
    while (!pending.empty()) {
        const int node = pending.back();
        pending.pop_back();
        if (node < 0 || node >= static_cast<int>(skeleton.nodes.size())) {
            continue;
        }
        const auto n = static_cast<std::size_t>(node);
        if (visited[n]) {
            continue;
        }
        visited[n] = true;
        math::Vector3 position;
        math::Quaternion rotation;
        DecomposeAffine(toWorld * t.animator.nodeGlobalTransforms[n], position, rotation);
        bone_pose_detail::CommitBoneWorldPose({ t.scene, skeleton, t.smr, t.animator, ownerInv },
                            node, position, rotation, scales[n]);
        for (const int child : skeleton.nodes[n].children) {
            pending.push_back(child);
        }
    }
}

/// @brief Rig の姿勢を Animator のノード行列とボーンのオブジェクトへ書き戻し、スキニング用の骨行列を GPU へ送る。
void CommitRagdollPose(const RagdollTarget& t, float weight, SolvedPose& solved)
{
    FBZZ_PROFILE_SCOPE("RagdollSystem::CommitPose");
    const math::Matrix4 ownerInv =
        math::Matrix4::Inverse(t.go.transform.GetWorldMatrix());
    std::vector<math::Vector3> scales(t.skeleton.nodes.size(), math::Vector3::ONE);
    for (std::size_t i = 0; i < scales.size(); ++i)
        if (const auto* bone = bone_pose_detail::BoneObject(t.scene, t.smr, static_cast<int>(i))) {
            scales[i] = bone->transform.worldScale;
        }
    BlendSolvedPoseIntoAnimator(t, weight, ownerInv, solved);
    CommitBoneObjects(t, ownerInv, scales);
    // 姿勢の境界を更新し、スキニング用の骨行列を GPU へ送る。
    UpdateSkinnedPoseBounds(t.animator, t.skeleton);

    if (t.ctx.resources && t.animator.skinningBuffer.IsValid()) {
        UploadBoneMatrices(t.animator, *t.ctx.resources);
    }
}

/// @brief Ragdoll 1 体を、判定・再構築・シミュレーション・姿勢の書き戻しの順に更新する。
void UpdateOneRagdoll(SystemContext& ctx, EntityID id, SolvedPose& solved)
{
    Scene& scene = ctx.scene;
    GameObject* go = scene.GetGameObject(id);
    if (!go) {
        return;
    }
    auto* ragdollPtr = go->GetComponent<RagdollComponent>();
    if (!ragdollPtr) {
        return;
    }
    RagdollComponent& ragdoll = *ragdollPtr;
    // 無効なオブジェクトと、停止中 (無効化・編集中で未実行) の Ragdoll は、状態を初期化して先へ進める。
    if (SkipInactiveRagdoll(ctx, *go, ragdoll)) {
        return;
    }
    RequestBeginOnStart(ragdoll);
    if (SkipIdleRagdoll(ragdoll)) {
        return;
    }

    // Animator とスキンメッシュのスケルトンが揃っていなければ、状態を記録して何もしない。
    auto* animator = go->GetComponent<AnimatorComponent>();
    if (!animator) {
        ragdoll.runtimeStatus  = RagdollStatus::NoAnimator;
        return;
    }
    auto* smr = bone_pose_detail::FindSkinnedMeshRenderer(*go);
    if (!smr || !smr->model || !smr->model->skeleton) {
        ragdoll.runtimeStatus  = RagdollStatus::NoSkinnedMesh;
        return;
    }
    const asset::Skeleton& skeleton = *smr->model->skeleton;
    if (animator->nodeGlobalTransforms.size() != skeleton.nodes.size()) {
        ragdoll.runtimeStatus = RagdollStatus::NoBones;
        return;
    }
    const RagdollTarget target{ctx, scene, *go, ragdoll, *animator, *smr, skeleton};
    RagdollRuntime& runtime = ragdoll.runtime;

    if (!SyncPhysicsDefinition(ragdoll)) {
        return;
    }
    // 実行中の再構築後は現在姿勢を捕獲し、垂れた部分木がバインドポーズへ跳ね戻ることを防ぐ。
    const bool rebuilding = NeedsRebuild(ragdoll, skeleton, go->transform.worldScale);
    if (rebuilding) {
        RebuildRig(target);
    }
    if (!PrepareRigPose(target)) {
        return;
    }

    RagdollRig& rig = *runtime.rig;
    const RagdollOwnerPose ownerPose{go->transform.worldPosition,go->transform.worldRotation};
    const bool capturedTargets = CaptureTargets(target, rebuilding, ownerPose);
    UpdateStandingTargets(target, ownerPose, capturedTargets);

    if (ragdoll.endRequested && ragdoll.phase != RagdollPhase::BlendOut) {
        BeginRagdollBlendOut(ragdoll);
    }

    // 固定刻みで進める回数を求める。
    const float elapsed = (ctx.simulating || (!ctx.playing && ragdoll.simulateInEditor))
        ? ctx.dt : 0.0f;
    const int steps = elapsed > 0.0f ? AccumulateRagdollSteps(runtime.remainingTime, elapsed) : 0;

    ApplyImpactSlack(ragdoll);

    ConfigureRigDynamics(rig, ragdoll);
    ConfigureRigContacts(rig, ragdoll);
    ApplyPendingImpulses(rig, ragdoll);
    StepRigFixed(target, steps);

    // 目標姿勢からのずれを測り、Rig の姿勢を取り出す。
    ragdoll.runtimeDeviation = rig.MeasureDeviation(runtime.bones);
    CollapseIfUnsupported(ragdoll);
    rig.WritePose(runtime.bones, solved.positions, solved.rotations);

    // 統計を記録し、重みに応じて Rig の姿勢を Animator のノード行列へ書き戻す。
    const float weight = math::Clamp01(ragdoll.weight);
    RecordRigStats(rig, ragdoll);
    if (weight <= 0.0f) {
        return;
    }
    CommitRagdollPose(target, weight, solved);
}
}

/// @note 骨 Transform の書き込みと smr の読み取りを宣言し、骨姿勢システム間の並列実行を防ぐ。
/// @see AnimatorSystem::GetAccess
ComponentAccess RagdollSystem::GetAccess() const
{
    return ComponentAccess{}
        .Reads<SkinnedMeshRenderer>()
        .Writes<RagdollComponent, AnimatorComponent, BoneComponent, Transform>();
}

OrderingHints RagdollSystem::GetOrder() const
{
    // 揺れものが確定させた姿勢がブレンド先になる。逆順だと戻り際に揺れが物理を打ち消す。
    return OrderingHints{}.After<SpringBoneSystem>();
}

void RagdollSystem::Update(SystemContext& ctx)
{
    FBZZ_PROFILE_SCOPE("RagdollSystem");

    Scene& scene = ctx.scene;

    // Ragdoll を持つ全オブジェクトを、1 体ずつ判定・シミュレーション・姿勢の書き戻しの順に更新する。
    const auto span     = scene.GetEntities<RagdollComponent>();
    const auto entities = std::vector<EntityID>(span.begin(), span.end());

    SolvedPose solved;
    for (EntityID id : entities) {
        UpdateOneRagdoll(ctx, id, solved);
    }
}

}
