/// @file    RagdollStandingControl.cpp
/// @brief   ラグドールの立位制限。アニメーションの根位置と骨長を保つ投影と、所有者の移動の運搬。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include "RagdollStandingControl.hpp"
#include "RagdollContacts.hpp"
#include <Engine/Scene/Ragdoll/RagdollRig.hpp>
#include <Engine/Scene/Ragdoll/StandingPose.hpp>
#include <Core/Profiler/ProfileScope.hpp>

#include <algorithm>
#include <utility>

namespace fbzz::scene {

RagdollStandingControl::RagdollStandingControl(RagdollRig& rig) : m_rig(rig) {}

void RagdollStandingControl::SetGuard(bool enabled, float maxDistance, float maxRadians)
{
    if (m_enabled != enabled) {
        m_hasPreviousOwnerPose = false;
    }
    m_enabled = enabled;
    m_maxDistance = std::max(maxDistance, 0.0f);
    m_maxRadians = std::max(maxRadians, 0.0f);
}

void RagdollStandingControl::Clear()
{
    m_targets.clear();
    m_hasPreviousOwnerPose = false;
    m_positions.clear();
    m_rotations.clear();
    m_localRotations.clear();
}

void RagdollStandingControl::RememberOwnerPose(const RagdollOwnerPose* ownerPose)
{
    m_hasPreviousOwnerPose = ownerPose != nullptr;
    if (ownerPose) {
        m_previousOwnerPose = *ownerPose;
    }
}

void RagdollStandingControl::ApplyTargetPose(const std::vector<RagdollBonePose>& bones)
{
    for (std::size_t boneIndex = 0; boneIndex < bones.size(); ++boneIndex) {
        m_targets[boneIndex].position = bones[boneIndex].position;
        m_targets[boneIndex].rotation = bones[boneIndex].rotation;
        m_targets[boneIndex].scale = bones[boneIndex].scale;
    }
}

void RagdollStandingControl::Project()
{
    if (m_targets.size() != m_rig.m_boneToBody.size()) {
        return;
    }
    FBZZ_PROFILE_SCOPE("RagdollStandingControl::Project");
    m_rig.WritePose(m_targets, m_positions, m_rotations);
    LimitStandingPose(m_targets, m_maxDistance, m_maxRadians,
                      m_positions, m_rotations, m_localRotations);
    for (std::size_t i = 0; i < m_rig.m_bodies.size(); ++i) {
        const auto boneIndex = static_cast<std::size_t>(m_rig.m_bodies[i].boneIndex);
        RagdollBonePose pose;
        pose.position = m_positions[boneIndex];
        pose.rotation = m_rotations[boneIndex];
        math::Vector3 position;
        math::Quaternion rotation;
        m_rig.BodyPoseFromBone(static_cast<int>(i), pose, position, rotation);
        m_positions[boneIndex] = position;
        m_rotations[boneIndex] = rotation;
    }

    // 上限の外から戻るときは固着を緩め、接地を維持したまま復帰が止まるのを防ぐ。
    const float recoverySlip = std::max(0.0f, m_rig.MeasureDeviation(m_targets) - m_maxDistance);
    // ガードは静的な支持面を越えない範囲まで。全身に共通の割合を使い、足だけを切り離さない。
    const bool coarseSupport = m_rig.m_solver.GetSubsteps() <= kCoarseSupportSubsteps;
    const auto up = -m_rig.m_solver.GetGravity().NormalizedOr(-math::Vector3::UP);
    const auto& contacts = m_rig.m_contact->Contacts();
    const auto& cache = m_rig.m_contact->Cache();
    const auto preservesSupport = [&](float weight) {
        for (std::size_t i = 0; i < contacts.size(); ++i) {
            const auto& contact = contacts[i];
            if (contact.IsOtherSolved() || (contact.GetOther() && !contact.GetOther()->IsStatic())) {
                continue;
            }
            const int index = m_rig.OwnBodyIndex(contact.GetBody());
            if (index < 0) {
                continue;
            }
            const auto& link = m_rig.m_bodies[static_cast<std::size_t>(index)];
            const auto boneIndex = static_cast<std::size_t>(link.boneIndex);
            const auto position = math::Vector3::Lerp(link.body->GetPosition(), m_positions[boneIndex], weight);
            const auto rotation = math::Quaternion::Slerp(link.body->GetRotation(), m_rotations[boneIndex], weight);
            // 法線が一定の支持面では、固着残差の境界で全身の補正率が跳ねないようにする。
            const bool smoothSlipTolerance = coarseSupport && IsFlatSupportContact(contact, cache[i].b, up);
            if (!contact.AllowsPoseCorrection(position, rotation, recoverySlip, smoothSlipTolerance)) {
                return false;
            }
        }
        return true;
    };
    float weight = 1.0f;
    if (!preservesSupport(weight)) {
        weight = 0.0f;
        float upper = 1.0f;
        for (int i = 0; i < 8; ++i) {
            const float middle = (weight + upper) * 0.5f;
            if (preservesSupport(middle)) {
                weight = middle;
            }
            else {
                upper = middle;
            }
        }
    }
    if (weight == 0.0f) {
        return;
    }
    for (const auto& link : m_rig.m_bodies) {
        const auto boneIndex = static_cast<std::size_t>(link.boneIndex);
        const auto& position = m_positions[boneIndex];
        const auto& rotation = m_rotations[boneIndex];
        link.body->SetPosition(weight == 1.0f ? position : math::Vector3::Lerp(link.body->GetPosition(), position, weight));
        link.body->SetRotation(weight == 1.0f ? rotation : math::Quaternion::Slerp(link.body->GetRotation(), rotation, weight));
    }
}

void RagdollStandingControl::TransportTargets(const std::vector<RagdollBonePose>& bones,
    const RagdollOwnerPose* ownerPose)
{
    const auto& previousPose = m_rig.m_driveTargetHistory.LatestPose();
    if (!m_enabled || previousPose.size() != bones.size()) {
        return;
    }

    const auto transportBody = [](physics::RigidBody& body, const math::Vector3& previousOrigin,
        const math::Vector3& currentOrigin, const math::Quaternion& rotationDelta) {
        body.SetPosition(currentOrigin + rotationDelta * (body.GetPosition() - previousOrigin));
        body.SetRotation((rotationDelta * body.GetRotation()).Normalized());
        body.SetVelocity(rotationDelta * body.GetVelocity());
        body.SetAngularVelocity(rotationDelta * body.GetAngularVelocity());
    };
    // 腰アニメーションを所有者の移動と混同すると、接地中の足まで毎フレーム動かしてしまう。
    /// @see Docs/design/active-ragdoll.md
    if (ownerPose) {
        if (!m_hasPreviousOwnerPose) {
            return;
        }
        const auto rotationDelta = (ownerPose->rotation * m_previousOwnerPose.rotation.Inverse()).Normalized();
        for (auto& link : m_rig.m_bodies) {
            transportBody(*link.body, m_previousOwnerPose.position, ownerPose->position, rotationDelta);
        }
        for (std::size_t boneIndex = 0; boneIndex < bones.size(); ++boneIndex) {
            if (bones[boneIndex].parent < 0) {
                m_rig.m_driveTargetHistory.TransportRoot(
                    boneIndex, m_previousOwnerPose.position, ownerPose->position, rotationDelta);
            }
        }
        return;
    }

    for (auto& link : m_rig.m_bodies) {
        int rootBoneIndex = link.boneIndex;
        while (bones[static_cast<std::size_t>(rootBoneIndex)].parent >= 0 &&
               bones[static_cast<std::size_t>(rootBoneIndex)].parent < rootBoneIndex) {
            rootBoneIndex = bones[static_cast<std::size_t>(rootBoneIndex)].parent;
        }
        const auto rootIndex = static_cast<std::size_t>(rootBoneIndex);
        const auto& previousRoot = previousPose[rootIndex];
        const auto& currentRoot = bones[rootIndex];
        const auto rotationDelta = (currentRoot.rotation * previousRoot.rotation.Inverse()).Normalized();
        transportBody(*link.body, previousRoot.position, currentRoot.position, rotationDelta);
    }
    for (std::size_t boneIndex = 0; boneIndex < bones.size(); ++boneIndex) {
        const auto& currentRoot = bones[boneIndex];
        if (currentRoot.parent >= 0) {
            continue;
        }
        const auto& previousRoot = previousPose[boneIndex];
        const auto rotationDelta = (currentRoot.rotation * previousRoot.rotation.Inverse()).Normalized();
        m_rig.m_driveTargetHistory.TransportRoot(boneIndex, previousRoot.position, currentRoot.position, rotationDelta);
    }
}

} // namespace fbzz::scene
