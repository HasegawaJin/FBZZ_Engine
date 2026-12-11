/// @file    RigDebugPasses.cpp
/// @brief   IK チェーン・SpringBone・ソケット / Transform 拘束の追従関係を描く。
/// @author  Hasegawa Jin
/// @date    2026-09-16
#include "DebugPasses.hpp"
#include <Engine/Asset/Model/Model.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/Components/Physics/ConstraintComponents.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::scene {

namespace {

constexpr float kMarker = 0.04f;

/// @brief IKSystem / SpringBoneSystem と同じ探し方 (自身 → 直下の子)。
SkinnedMeshRenderer* FindRigRenderer(GameObject& owner)
{
    if (auto* renderer = owner.GetComponent<SkinnedMeshRenderer>()) {
        return renderer;
    }
    for (int i = 0, count = owner.GetChildCount(); i < count; ++i)
        if (GameObject* child = owner.GetChild(i))
            if (auto* renderer = child->GetComponent<SkinnedMeshRenderer>()) {
                return renderer;
            }
    return nullptr;
}

/// @brief ノード番号の骨 GameObject。範囲外や未生成なら nullptr。
GameObject* BoneObject(Scene& scene, const SkinnedMeshRenderer& smr, int nodeIndex)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(smr.nodeEntities.size())) {
        return nullptr;
    }
    return scene.GetGameObject(smr.nodeEntities[static_cast<size_t>(nodeIndex)]);
}

/// @brief 骨名の完全一致だけを引く。IKSystem のヒューマノイド別名解決はここでは真似しない。
GameObject* BoneByName(Scene& scene, const SkinnedMeshRenderer& smr, const std::string& name)
{
    if (!smr.model || !smr.model->skeleton) {
        return nullptr;
    }
    const auto& nodeMap = smr.model->skeleton->nodeMap;
    const auto it = nodeMap.find(name);
    return it == nodeMap.end() ? nullptr : BoneObject(scene, smr, it->second);
}

math::Vector3 ScaledRotate(const Transform& tf, const math::Vector3& local)
{
    return tf.worldRotation * math::Vector3{ local.x * tf.worldScale.x,
                                             local.y * tf.worldScale.y,
                                             local.z * tf.worldScale.z };
}

/// @brief base の子孫から name の GameObject を幅優先で探す。見つからなければ nullptr。
GameObject* FindDescendantByName(GameObject& base, const std::string& name)
{
    std::vector<GameObject*> open{ &base };
    for (size_t i = 0; i < open.size(); ++i) {
        GameObject* current = open[i];
        if (current->name == name) {
            return current;
        }
        for (int c = 0, count = current->GetChildCount(); c < count; ++c)
            if (GameObject* child = current->GetChild(c)) {
                open.push_back(child);
            }
    }
    return nullptr;
}

} // namespace

/// @name 逆運動学の表示

std::string_view IKDebugPass::Name() const
{
    return "IKDebug";
}

bool IKDebugPass::IsEnabled(const Inputs& in) const
{
    return in.view.debugView.showIK;
}

void IKDebugPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    constexpr math::Vector4 kChainColor    = { 0.30f, 0.90f, 1.00f, 1.0f };
    constexpr math::Vector4 kDisabledColor = { 0.45f, 0.50f, 0.55f, 1.0f };
    constexpr math::Vector4 kTargetColor   = { 1.00f, 0.35f, 0.35f, 1.0f };
    constexpr math::Vector4 kPoleColor     = { 1.00f, 0.80f, 0.30f, 1.0f };

    in.BeginLines();
    std::vector<math::Vector3> joints;
    for (EntityID id : in.view.scene.GetEntities<IKSolverComponent>()) {
        GameObject* go = in.view.scene.GetGameObject(id);
        auto* ik = in.view.scene.GetComponent<IKSolverComponent>(id);
        if (!go || !ik || !go->activeInHierarchy()) {
            continue;
        }
        SkinnedMeshRenderer* smr = FindRigRenderer(*go);
        if (!smr) {
            continue;
        }

        for (const IKChain& chain : ik->chains) {
            const bool live = ik->enabled && chain.enabled && chain.weight > 0.0f;
            joints.clear();
            for (const std::string& boneName : chain.boneNames)
                if (GameObject* bone = BoneByName(in.view.scene, *smr, boneName)) {
                    joints.push_back(bone->transform.worldPosition);
                }
            if (joints.empty()) {
                continue;
            }

            const math::Vector4 color = live ? kChainColor : kDisabledColor;
            in.Draw().Polyline(joints, false, color);
            for (const math::Vector3& joint : joints) {
                in.Draw().Sphere(joint, kMarker, color);
            }

            if (GameObject* target = in.view.scene.GetGameObject(chain.targetEntity)) {
                const math::Vector3 goal = target->transform.worldPosition + chain.targetOffset;
                in.Draw().Box(goal, { kMarker * 1.5f, kMarker * 1.5f, kMarker * 1.5f },
                                         kTargetColor);
                in.Draw().LineDashed(joints.back(), goal, kTargetColor, 0.05f, 16);
            }
            if (GameObject* pole = in.view.scene.GetGameObject(chain.poleEntity)) {
                const math::Vector3 polePosition = pole->transform.worldPosition;
                in.Draw().Sphere(polePosition, kMarker * 1.5f, kPoleColor);
                if (joints.size() >= 2) {
                    in.Draw().LineDashed(joints[joints.size() / 2], polePosition,
                                                    kPoleColor, 0.05f, 16);
                }
            }
        }
    }
    in.Draw().Flush();
}

/// @name ばねボーンの表示

std::string_view SpringBoneDebugPass::Name() const
{
    return "SpringBoneDebug";
}

bool SpringBoneDebugPass::IsEnabled(const Inputs& in) const
{
    return in.view.debugView.showSpringBones;
}

void SpringBoneDebugPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    constexpr math::Vector4 kBoneColor     = { 0.95f, 0.55f, 1.00f, 1.0f };
    constexpr math::Vector4 kColliderColor = { 0.40f, 1.00f, 0.60f, 1.0f };

    in.BeginLines();
    for (EntityID id : in.view.scene.GetEntities<SpringBoneComponent>()) {
        GameObject* go = in.view.scene.GetGameObject(id);
        auto* spring = in.view.scene.GetComponent<SpringBoneComponent>(id);
        if (!go || !spring || !spring->enabled || !go->activeInHierarchy()) {
            continue;
        }
        SkinnedMeshRenderer* smr = FindRigRenderer(*go);
        if (!smr) {
            continue;
        }

        // nodes は SpringBoneSystem が初回に組む。未構築 (編集中で一度も回っていない) なら骨だけ出ない。
        for (const SpringBoneChain& chain : spring->chains) {
            if (!chain.enabled) {
                continue;
            }
            for (const SpringBoneNodeState& node : chain.nodes) {
                GameObject* bone = BoneObject(in.view.scene, *smr, node.nodeIndex);
                if (!bone) {
                    continue;
                }
                in.Draw().Line(bone->transform.worldPosition, node.currentTail, kBoneColor);
                in.Draw().Sphere(node.currentTail, (std::max)(chain.radius, 0.005f),
                                            kBoneColor);
            }
        }

        // 位置の解き方は SpringBoneSystem の ResolvedCollider と同じ (骨の TRS、半径は最大スケール)。
        for (const SpringBoneCollider& collider : spring->colliders) {
            if (!collider.enabled || collider.radius <= 0.0f) {
                continue;
            }
            GameObject* base = collider.boneName.empty() ? go : BoneByName(in.view.scene, *smr, collider.boneName);
            if (!base) {
                continue;
            }
            const Transform& tf = base->transform;
            const float scale = (std::max)({ std::abs(tf.worldScale.x), std::abs(tf.worldScale.y),
                                             std::abs(tf.worldScale.z) });
            const float radius = collider.radius * scale;
            const math::Vector3 start = tf.worldPosition + ScaledRotate(tf, collider.offset);
            if (collider.shape != SpringBoneColliderShape::Capsule) {
                in.Draw().Sphere(start, radius, kColliderColor);
                continue;
            }
            const math::Vector3 end = tf.worldPosition + ScaledRotate(tf, collider.tailOffset);
            in.Draw().Sphere(start, radius, kColliderColor);
            in.Draw().Sphere(end, radius, kColliderColor);
            in.Draw().Line(start, end, kColliderColor);
        }
    }
    in.Draw().Flush();
}

/// @name ソケットと変換制約

std::string_view AttachmentDebugPass::Name() const
{
    return "AttachmentDebug";
}

bool AttachmentDebugPass::IsEnabled(const Inputs& in) const
{
    return in.view.debugView.showAttachments;
}

void AttachmentDebugPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    constexpr math::Vector4 kSocketColor     = { 0.35f, 1.00f, 0.85f, 1.0f };
    constexpr math::Vector4 kConstraintColor = { 1.00f, 0.65f, 0.25f, 1.0f };
    constexpr math::Vector4 kMissingColor    = { 1.00f, 0.25f, 0.20f, 1.0f };

    in.BeginLines();

    for (EntityID id : in.view.scene.GetEntities<SocketAttachmentComponent>()) {
        GameObject* go = in.view.scene.GetGameObject(id);
        auto* socket = in.view.scene.GetComponent<SocketAttachmentComponent>(id);
        if (!go || !socket || !socket->enabled || !go->activeInHierarchy()) {
            continue;
        }
        const math::Vector3 self = go->transform.worldPosition;

        // 目標が空なら親を起点にする (ソケットは祖先側のリグに生えていることが多い)。
        GameObject* base = socket->target.IsAssigned() ? socket->target.Resolve(in.view.scene) : go->GetParent();
        GameObject* anchor = base;
        if (base && !socket->socketName.empty()) {
            anchor = FindDescendantByName(*base, socket->socketName);
        }
        if (!anchor) {
            in.Draw().Sphere(self, kMarker * 2.0f, kMissingColor);
            continue;
        }
        const math::Vector3 socketPosition = anchor->transform.worldPosition;
        in.Draw().LineDashed(socketPosition, self, kSocketColor, 0.05f, 16);
        in.Draw().Box(socketPosition, { kMarker, kMarker, kMarker },
                                 anchor->transform.worldRotation, kSocketColor);
    }

    for (EntityID id : in.view.scene.GetEntities<TransformConstraintComponent>()) {
        GameObject* go = in.view.scene.GetGameObject(id);
        auto* constraint = in.view.scene.GetComponent<TransformConstraintComponent>(id);
        if (!go || !constraint || !constraint->enabled || !go->activeInHierarchy()) {
            continue;
        }
        const math::Vector3 self = go->transform.worldPosition;
        GameObject* target = constraint->target.Resolve(in.view.scene);
        if (!target) {
            in.Draw().Sphere(self, kMarker * 2.0f, kMissingColor);
            continue;
        }
        const math::Vector3 targetPosition = target->transform.worldPosition;
        const float weight = std::clamp(constraint->weight, 0.0f, 1.0f);
        const math::Vector4 color = { kConstraintColor.x, kConstraintColor.y, kConstraintColor.z,
                                      0.35f + 0.65f * weight };
        in.Draw().Arrow(self, targetPosition, 0.12f, 0.04f, color);
    }

    in.Draw().Flush();
}

} // namespace fbzz::scene
