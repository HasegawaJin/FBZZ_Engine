/// @file    IKTargetReferences.cpp
/// @brief   IK の永続ターゲット参照の解決と設定。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#include <Engine/Scene/Animation/IKTargetReferences.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

namespace fbzz::scene {
namespace {

void ResolveReference(Scene& scene, ObjectReference& reference,
    EntityID& entityAlias, std::string& guidAlias)
{
    GameObject* target = nullptr;
    const uint64_t generation = scene.GetRenderSceneGeneration();
    if (!reference.guid.empty()) {
        if (reference.sceneGeneration == generation) {
            target = scene.GetGameObject(reference.id);
        }
        if (!target || target->instanceId != reference.guid) {
            target = scene.FindByGuid(reference.guid);
        }
    }
    reference.id = target ? target->GetID() : EntityID::INVALID;
    reference.sceneGeneration = generation;
    entityAlias = reference.id;
    guidAlias = reference.guid;
}

bool SetReference(Scene& scene, EntityID targetId, ObjectReference& reference,
    EntityID& entityAlias, std::string& guidAlias)
{
    GameObject* target = scene.GetGameObject(targetId);
    if (!target || target->instanceId.empty()) {
        return false;
    }
    reference = {target->instanceId, target->GetID(), scene.GetRenderSceneGeneration()};
    entityAlias = reference.id;
    guidAlias = reference.guid;
    return true;
}

} // namespace

void ResolveIKTargetReferences(Scene& scene, IKSolverComponent& solver)
{
    for (IKChain& chain : solver.chains) {
        ResolveReference(scene, chain.targetReference, chain.targetEntity, chain.targetGuid);
        ResolveReference(scene, chain.poleReference, chain.poleEntity, chain.poleGuid);
    }
}

bool SetIKTargetReference(Scene& scene, IKChain& chain, EntityID target)
{
    if (!target.IsValid()) {
        ClearIKTargetReference(chain);
        return true;
    }
    return SetReference(scene, target, chain.targetReference, chain.targetEntity, chain.targetGuid);
}

bool SetIKPoleReference(Scene& scene, IKChain& chain, EntityID target)
{
    if (!target.IsValid()) {
        ClearIKPoleReference(chain);
        return true;
    }
    return SetReference(scene, target, chain.poleReference, chain.poleEntity, chain.poleGuid);
}

void ClearIKTargetReference(IKChain& chain)
{
    chain.targetReference = {};
    chain.targetEntity = EntityID::INVALID;
    chain.targetGuid.clear();
}

void ClearIKPoleReference(IKChain& chain)
{
    chain.poleReference = {};
    chain.poleEntity = EntityID::INVALID;
    chain.poleGuid.clear();
}

} // namespace fbzz::scene
