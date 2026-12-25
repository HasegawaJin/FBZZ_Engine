/// @file    WorldPoseHelpers.cpp
/// @brief   scale を保持する位置・回転のワールド姿勢更新。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include "WorldPoseHelpers.hpp"
#include <Engine/Scene/GameObject.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene::world_pose_detail {

void WriteWorldPoseToTransform(GameObject& go, const math::Vector3& worldPosition,
                                const math::Quaternion& worldRotation)
{
    auto& tf = go.transform;
    if (auto* parent = go.GetParent()) {
        const auto& parentTf = parent->transform;
        const math::Quaternion invParentRot = parentTf.worldRotation.Inverse();
        const math::Vector3 parentSpace = invParentRot * (worldPosition - parentTf.worldPosition);
        tf.position = {
            parentTf.worldScale.x == 0.0f ? 0.0f : parentSpace.x / parentTf.worldScale.x,
            parentTf.worldScale.y == 0.0f ? 0.0f : parentSpace.y / parentTf.worldScale.y,
            parentTf.worldScale.z == 0.0f ? 0.0f : parentSpace.z / parentTf.worldScale.z
        };
        tf.rotation = (invParentRot * worldRotation).Normalized();
    } else {
        tf.position = worldPosition;
        tf.rotation = worldRotation;
    }
    tf.worldPosition = worldPosition;
    tf.worldRotation = worldRotation;
}

}
