/// @file    BonePoseHelpers.cpp
/// @brief   骨姿勢の共通探索とスキニング行列・Transform の同期。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include "BonePoseHelpers.hpp"

#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>

#include <algorithm>
#include <cstddef>
#include <vector>

namespace fbzz::scene::bone_pose_detail {

namespace {

void RecalcBoneMatrix(const asset::Skeleton& skeleton,
                      const std::vector<math::Matrix4>& nodeGlobalTransforms,
                      std::vector<math::Matrix4>& boneMatrices,
                      int nodeIndex)
{
    if (nodeIndex < 0 ||
        nodeIndex >= static_cast<int>(skeleton.nodes.size()) ||
        nodeIndex >= static_cast<int>(nodeGlobalTransforms.size())) {
        return;
    }

    const int boneIndex = skeleton.nodes[static_cast<std::size_t>(nodeIndex)].boneIndex;
    if (boneIndex < 0 ||
        boneIndex >= static_cast<int>(boneMatrices.size()) ||
        boneIndex >= static_cast<int>(skeleton.bones.size())) {
        return;
    }

    boneMatrices[static_cast<std::size_t>(boneIndex)] =
        skeleton.rootInverseTransform
      * nodeGlobalTransforms[static_cast<std::size_t>(nodeIndex)]
      * skeleton.bones[static_cast<std::size_t>(boneIndex)].offsetMatrix;
}

}

SkinnedMeshRenderer* FindSkinnedMeshRenderer(GameObject& owner)
{
    if (auto* renderer = owner.GetComponent<SkinnedMeshRenderer>()) {
        return renderer;
    }
    for (int i = 0, count = owner.GetChildCount(); i < count; ++i) {
        if (auto* child = owner.GetChild(i)) {
            if (auto* renderer = child->GetComponent<SkinnedMeshRenderer>()) {
                return renderer;
            }
        }
    }
    return nullptr;
}

std::string CanonicalBoneName(std::string name)
{
    std::replace(name.begin(), name.end(), '\\', '/');
    const std::string helper = "_$AssimpFbx$_";
    if (const std::size_t helperPos = name.find(helper); helperPos != std::string::npos) {
        name = name.substr(0, helperPos);
    }
    if (const std::size_t pathPos = name.find_last_of('/'); pathPos != std::string::npos) {
        name = name.substr(pathPos + 1);
    }
    return name;
}

int FindBoneNode(const asset::Skeleton& skeleton, const std::string& boneName)
{
    if (boneName.empty()) {
        return -1;
    }
    if (const auto exact = skeleton.nodeMap.find(boneName); exact != skeleton.nodeMap.end()) {
        return exact->second;
    }
    for (std::size_t i = 0; i < skeleton.nodes.size(); ++i) {
        if (CanonicalBoneName(skeleton.nodes[i].name) == boneName) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

GameObject* BoneObject(Scene& scene, const SkinnedMeshRenderer& renderer, int nodeIndex)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(renderer.nodeEntities.size())) {
        return nullptr;
    }
    return scene.GetGameObject(renderer.nodeEntities[static_cast<std::size_t>(nodeIndex)]);
}

void CommitBoneWorldPose(const BonePoseTarget& target,
                         int nodeIndex,
                         const math::Vector3& worldPosition,
                         const math::Quaternion& worldRotation,
                         const math::Vector3& worldScale)
{
    AnimatorComponent& animator = target.animator;
    if (nodeIndex < 0 ||
        nodeIndex >= static_cast<int>(target.renderer.nodeEntities.size()) ||
        nodeIndex >= static_cast<int>(animator.nodeGlobalTransforms.size())) {
        return;
    }

    const math::Matrix4 rootTransform =
        math::Matrix4::Inverse(target.skeleton.rootInverseTransform);
    animator.nodeGlobalTransforms[static_cast<std::size_t>(nodeIndex)] =
        rootTransform * target.ownerInv *
        math::Matrix4::TRS(worldPosition, worldRotation, worldScale);
    RecalcBoneMatrix(target.skeleton, animator.nodeGlobalTransforms, animator.boneMatrices, nodeIndex);

    if (GameObject* bone = BoneObject(target.scene, target.renderer, nodeIndex)) {
        SetWorldPose(*bone, worldPosition, worldRotation, worldScale);
    }
}

}
