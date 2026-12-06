/// @file    SceneRigCodec.cpp
/// @brief   シーンの保存形式から IK・スプリングボーン・ラグドール・ボーン所有者の参照を復元するコーデック。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneRigCodec.hpp"
#include "SceneCodecSupport.hpp"
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include <Engine/Scene/Components/Physics/RagdollComponent.hpp>
#include <Engine/Scene/Animation/IKTargetReferences.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>

namespace fbzz::scene::scene_codec {

using util::ArrToQuat;
using util::ArrToVec3;
using util::QuatToArr;
using util::Vec3ToArr;

IKSolverComponent ReadIKSolverComponent(const toml::table& ikTable)
{
    IKSolverComponent ikSolver{};
    SceneReadReflector componentReader(ikTable);
    ikSolver.Reflect(componentReader);
    if (const auto* chains = ikTable["chains"].as_array()) {
        for (const auto& chainNode : *chains) {
            const auto* chainTable = chainNode.as_table();
            if (!chainTable) {
                continue;
            }
            IKChain chain{};
            const int64_t solverType = (*chainTable)["type"].value_or(
                static_cast<int64_t>(IKSolverType::TwoBone));
            chain.type = solverType >= static_cast<int64_t>(IKSolverType::TwoBone) &&
                         solverType <= static_cast<int64_t>(IKSolverType::FullBodyBiped)
                ? static_cast<IKSolverType>(solverType) : IKSolverType::TwoBone;
            chain.order = static_cast<int>((*chainTable)["order"].value_or(int64_t{0}));
            chain.weight = static_cast<float>((*chainTable)["weight"].value_or(1.0));
            chain.enabled = (*chainTable)["enabled"].value_or(true);
            if (const auto* boneNames = (*chainTable)["boneNames"].as_array()) {
                for (const auto& boneName : *boneNames)
                    if (auto value = boneName.value<std::string>()) {
                        chain.boneNames.push_back(*value);
                    }
            }
            chain.maxExtension = static_cast<float>((*chainTable)["maxExtension"].value_or(0.98));
            chain.softness = static_cast<float>((*chainTable)["softness"].value_or(0.05));
            chain.minBendAngleDegrees = static_cast<float>(
                (*chainTable)["minBendAngleDegrees"].value_or(0.0));
            chain.maxBendAngleDegrees = static_cast<float>(
                (*chainTable)["maxBendAngleDegrees"].value_or(175.0));
            chain.targetOffset = ArrToVec3((*chainTable)["targetOffset"].as_array(), math::Vector3::ZERO);
            chain.autoPoleLocalDirection = ArrToVec3(
                (*chainTable)["autoPoleLocalDirection"].as_array(), math::Vector3::ZERO);
            if (const auto* rotation = (*chainTable)["handRotationOffset"].as_array()) {
                chain.handRotationOffset = ArrToQuat(rotation);
            }
            chain.handRotationWeight = static_cast<float>(
                (*chainTable)["handRotationWeight"].value_or(1.0));
            chain.fullBodyIterations = static_cast<int>(
                (*chainTable)["fullBodyIterations"].value_or(int64_t{4}));
            chain.fullBodyMaxRotationDegrees = static_cast<float>(
                (*chainTable)["fullBodyMaxRotationDegrees"].value_or(75.0));
            chain.fullBodyTolerance = static_cast<float>(
                (*chainTable)["fullBodyTolerance"].value_or(0.005));
            chain.targetName = (*chainTable)["targetName"].value_or(std::string{});
            chain.targetGuid = (*chainTable)["targetGuid"].value_or(std::string{});
            chain.poleName = (*chainTable)["poleName"].value_or(std::string{});
            chain.poleGuid = (*chainTable)["poleGuid"].value_or(std::string{});
            chain.autoPole = (*chainTable)["autoPole"].value_or(false);
            chain.useAnimatorIKWeight = (*chainTable)["useAnimatorIKWeight"].value_or(true);
            chain.rayUpRatio = static_cast<float>((*chainTable)["rayUpRatio"].value_or(0.5));
            chain.rayDownRatio = static_cast<float>((*chainTable)["rayDownRatio"].value_or(1.2));
            chain.footSurfaceOffset = static_cast<float>(
                (*chainTable)["footSurfaceOffset"].value_or(0.05));
            chain.correctionDeadZone = static_cast<float>(
                (*chainTable)["correctionDeadZone"].value_or(0.025));
            chain.maxCorrection = static_cast<float>((*chainTable)["maxCorrection"].value_or(0.12));
            chain.footPlantDistance = static_cast<float>(
                (*chainTable)["footPlantDistance"].value_or(0.06));
            chain.smoothTime = static_cast<float>((*chainTable)["smoothTime"].value_or(0.10));
            chain.footNormalAxis = ArrToVec3(
                (*chainTable)["footNormalAxis"].as_array(), math::Vector3::ZERO);
            chain.adjustHip = (*chainTable)["adjustHip"].value_or(true);
            chain.hipBoneName = (*chainTable)["hipBoneName"].value_or(std::string{"Hips"});
            chain.hipWeight = static_cast<float>((*chainTable)["hipWeight"].value_or(1.0));
            chain.maxHipLowering = static_cast<float>((*chainTable)["maxHipLowering"].value_or(0.10));
            chain.maxHipRaising = static_cast<float>((*chainTable)["maxHipRaising"].value_or(0.0));
            chain.hipBendReserve = static_cast<float>((*chainTable)["hipBendReserve"].value_or(0.0));
            chain.useRagdollFootShape = (*chainTable)["useRagdollFootShape"].value_or(true);
            chain.spineAutoWeight = (*chainTable)["spineAutoWeight"].value_or(false);
            chain.spineFlatWeight = static_cast<float>(
                (*chainTable)["spineFlatWeight"].value_or(0.05));
            chain.spineSlopeRampMeters = static_cast<float>(
                (*chainTable)["spineSlopeRampMeters"].value_or(0.10));
            chain.lookAtAxis = ArrToVec3(
                (*chainTable)["lookAtAxis"].as_array(), math::Vector3::FORWARD);
            chain.lookAtUpAxis = ArrToVec3(
                (*chainTable)["lookAtUpAxis"].as_array(), math::Vector3::UP);
            chain.lookAtClampAngle = static_cast<float>(
                (*chainTable)["lookAtClampAngle"].value_or(90.0));
            chain.lookAtSpeed = static_cast<float>((*chainTable)["lookAtSpeed"].value_or(10.0));

            SceneReadReflector chainReader(*chainTable);
            chainReader.ObjectReferenceField("targetReference", chain.targetReference);
            chainReader.ObjectReferenceField("poleReference", chain.poleReference);
            chain.targetReferenceMigrationPending = !chainTable->contains("targetReference");
            chain.poleReferenceMigrationPending = !chainTable->contains("poleReference");
            ikSolver.chains.push_back(std::move(chain));
        }
    }
    return ikSolver;
}

void ResolveBoneOwners(Scene& scene, const toml::array& objects, const GuidIndex& guids)
{
    for (const auto& item : objects) {
        const auto* object = item.as_table();
        if (!object) {
            continue;
        }
        const auto* boneTable = (*object)["BoneComponent"].as_table();
        if (!boneTable) {
            continue;
        }

        const std::string ownerGuid = (*boneTable)["skinnedMeshOwnerGuid"].value_or(std::string{});
        const std::string ownerName = (*boneTable)["skinnedMeshOwner"].value_or(std::string{});
        if (ownerGuid.empty() && ownerName.empty()) {
            continue;
        }

        // 同じモデルを複数配置するとボーン名が重複するため、ボーン自身の検索にも GUID を優先する。
        const std::string boneGuid = (*object)["instanceId"].value_or(std::string{});
        auto* boneObject = boneGuid.empty() ? nullptr : guids.Find(boneGuid);
        if (!boneObject) {
            boneObject = scene.Find((*object)["name"].value_or(std::string{}));
        }
        if (!boneObject) {
            continue;
        }
        auto* bone = boneObject->GetComponent<BoneComponent>();
        if (!bone) {
            continue;
        }

        auto* owner = ownerGuid.empty() ? nullptr : guids.Find(ownerGuid);
        if (!owner && !ownerName.empty()) {
            owner = scene.Find(ownerName);
        }
        if (owner) {
            bone->skinnedMeshEntity = owner->GetID();
        }
    }
}

void ReadRigComponents(GameObject& go, const toml::table& object)
{
    // シーン全体の復元と追加入力で同じ IK 参照形式を読む。
    if (const auto* ikTable = object["IKSolverComponent"].as_table()) {
        go.AddComponent<IKSolverComponent>(ReadIKSolverComponent(*ikTable));
    }

    if (auto* springTbl = object["SpringBoneComponent"].as_table()) {
        SpringBoneComponent spring{};
        spring.enabled          = (*springTbl)["enabled"].value_or(true);
        spring.simulateInEditor = (*springTbl)["simulateInEditor"].value_or(true);
        spring.teleportResetDistance =
            (float)(*springTbl)["teleportResetDistance"].value_or(1.0);

        if (const auto* chainsArr = (*springTbl)["chains"].as_array()) {
            for (const auto& elem : *chainsArr) {
                const auto* chainTbl = elem.as_table();
                if (!chainTbl) {
                    continue;
                }
                SpringBoneChain chain{};
                chain.enabled      = (*chainTbl)["enabled"].value_or(true);
                chain.rootBoneName = (*chainTbl)["rootBoneName"].value_or(std::string{});
                chain.maxDepth     = (int)(*chainTbl)["maxDepth"].value_or((int64_t)0);
                chain.stiffness    = (float)(*chainTbl)["stiffness"].value_or(0.6);
                chain.damping      = (float)(*chainTbl)["damping"].value_or(0.4);
                chain.gravityPower = (float)(*chainTbl)["gravityPower"].value_or(0.0);
                chain.gravityDirection =
                    ArrToVec3((*chainTbl)["gravityDirection"].as_array(),
                              math::Vector3{ 0.0f, -1.0f, 0.0f });
                chain.radius         = (float)(*chainTbl)["radius"].value_or(0.02);
                chain.limitAngle     = (float)(*chainTbl)["limitAngle"].value_or(60.0);
                chain.weight         = (float)(*chainTbl)["weight"].value_or(1.0);
                chain.leafTailLength = (float)(*chainTbl)["leafTailLength"].value_or(0.03);
                spring.chains.push_back(std::move(chain));
            }
        }

        if (const auto* collidersArr = (*springTbl)["colliders"].as_array()) {
            for (const auto& elem : *collidersArr) {
                const auto* colliderTbl = elem.as_table();
                if (!colliderTbl) {
                    continue;
                }
                SpringBoneCollider collider{};
                collider.enabled  = (*colliderTbl)["enabled"].value_or(true);
                collider.boneName = (*colliderTbl)["boneName"].value_or(std::string{});
                const int64_t shape = (*colliderTbl)["shape"].value_or((int64_t)0);
                collider.shape = shape == 1
                    ? SpringBoneColliderShape::Capsule
                    : SpringBoneColliderShape::Sphere;
                collider.offset =
                    ArrToVec3((*colliderTbl)["offset"].as_array(), math::Vector3::ZERO);
                collider.tailOffset =
                    ArrToVec3((*colliderTbl)["tailOffset"].as_array(), math::Vector3::ZERO);
                collider.radius = (float)(*colliderTbl)["radius"].value_or(0.05);
                spring.colliders.push_back(std::move(collider));
            }
        }
        go.AddComponent<SpringBoneComponent>(std::move(spring));
    }

    // 実行状態 (rig / phase) は保存しない。ラグドールは倒れる数秒のための一時状態で、
    // シーンに焼き付いていると Play した瞬間に崩れている。
    ReadComponentReflected<RagdollComponent>(go, object, "RagdollComponent");
}

namespace {

/// @brief 解除済みの IK 参照をキャッシュ済み EntityID から復活させず、保存用の GUID を選ぶ。
std::string SavedIKReferenceGuid(const ObjectReference& reference,
                                 bool migrationPending,
                                 EntityID legacyEntity,
                                 const std::string& legacyGuid,
                                 const Scene& scene)
{
    if (!migrationPending) {
        return reference.guid;
    }
    if (!reference.guid.empty()) {
        return reference.guid;
    }
    if (legacyEntity.IsValid()) {
        const GameObject* target = scene.GetGameObject(legacyEntity);
        if (target && !target->instanceId.empty()) {
            return target->instanceId;
        }
    }
    return legacyGuid;
}

/// @brief 正規の IK ターゲットが設定されている場合だけ、旧形式用の名前を保存する。
std::string SavedIKReferenceName(const std::string& guid,
                                 const std::string& legacyName,
                                 bool migrationPending,
                                 Scene& scene,
                                 std::optional<GuidIndex>& guids)
{
    if (guid.empty()) {
        return migrationPending ? legacyName : std::string{};
    }
    if (!legacyName.empty()) {
        return legacyName;
    }
    if (!guids) {
        guids.emplace(scene, false);
    }
    const GameObject* target = guids->Find(guid);
    return target ? target->name : legacyName;
}

} // namespace

void WriteRigComponents(GameObject& go, toml::table& goTbl, Scene& scene,
                     std::optional<GuidIndex>& ikReferenceGuids)
{
    // IKSolverComponent: targetEntity / poleEntity は EntityID (実行ごとに変わる) ため、
    // 参照先 GameObject の名前として保存し、ロード後の Pass 3 で解決する。
    if (auto* ikSolver = go.GetComponent<IKSolverComponent>()) {
        toml::table ikTbl;
        SceneWriteReflector ikWriter(ikTbl, &scene);
        ikSolver->Reflect(ikWriter);
        toml::array chainsArr;
        for (const auto& chain : ikSolver->chains) {
            toml::table chainTbl;
            chainTbl.insert("type",          static_cast<int64_t>(chain.type));
            chainTbl.insert("order",         (int64_t)chain.order);
            chainTbl.insert("weight",        (double)chain.weight);
            chainTbl.insert("enabled",       chain.enabled);
            toml::array boneNames;
            for (const auto& boneName : chain.boneNames) {
                boneNames.push_back(boneName);
            }
            chainTbl.insert("boneNames",      std::move(boneNames));
            chainTbl.insert("maxExtension",   (double)chain.maxExtension);
            chainTbl.insert("softness",       (double)chain.softness);
            chainTbl.insert("minBendAngleDegrees", (double)chain.minBendAngleDegrees);
            chainTbl.insert("maxBendAngleDegrees", (double)chain.maxBendAngleDegrees);
            chainTbl.insert("targetOffset",   Vec3ToArr(chain.targetOffset));
            chainTbl.insert("autoPoleLocalDirection", Vec3ToArr(chain.autoPoleLocalDirection));
            chainTbl.insert("handRotationOffset", QuatToArr(chain.handRotationOffset));
            chainTbl.insert("handRotationWeight", (double)chain.handRotationWeight);
            chainTbl.insert("fullBodyIterations", (int64_t)chain.fullBodyIterations);
            chainTbl.insert("fullBodyMaxRotationDegrees",
                            (double)chain.fullBodyMaxRotationDegrees);
            chainTbl.insert("fullBodyTolerance", (double)chain.fullBodyTolerance);
            chainTbl.insert("useAnimatorIKWeight", chain.useAnimatorIKWeight);
            chainTbl.insert("rayUpRatio",          (double)chain.rayUpRatio);
            chainTbl.insert("rayDownRatio",        (double)chain.rayDownRatio);
            chainTbl.insert("footSurfaceOffset",   (double)chain.footSurfaceOffset);
            chainTbl.insert("correctionDeadZone",  (double)chain.correctionDeadZone);
            chainTbl.insert("maxCorrection",       (double)chain.maxCorrection);
            chainTbl.insert("footPlantDistance",   (double)chain.footPlantDistance);
            chainTbl.insert("smoothTime",          (double)chain.smoothTime);
            chainTbl.insert("footNormalAxis",      Vec3ToArr(chain.footNormalAxis));
            chainTbl.insert("adjustHip",           chain.adjustHip);
            chainTbl.insert("hipBoneName",         chain.hipBoneName);
            chainTbl.insert("hipWeight",           (double)chain.hipWeight);
            chainTbl.insert("maxHipLowering",      (double)chain.maxHipLowering);
            chainTbl.insert("maxHipRaising",       (double)chain.maxHipRaising);
            chainTbl.insert("hipBendReserve",      (double)chain.hipBendReserve);
            chainTbl.insert("useRagdollFootShape", chain.useRagdollFootShape);
            chainTbl.insert("spineAutoWeight",      chain.spineAutoWeight);
            chainTbl.insert("spineFlatWeight",     (double)chain.spineFlatWeight);
            chainTbl.insert("spineSlopeRampMeters",(double)chain.spineSlopeRampMeters);
            chainTbl.insert("lookAtAxis",          Vec3ToArr(chain.lookAtAxis));
            chainTbl.insert("lookAtUpAxis",        Vec3ToArr(chain.lookAtUpAxis));
            chainTbl.insert("lookAtClampAngle",    (double)chain.lookAtClampAngle);
            chainTbl.insert("lookAtSpeed",         (double)chain.lookAtSpeed);
            const std::string savedTargetGuid = SavedIKReferenceGuid(
                chain.targetReference, chain.targetReferenceMigrationPending,
                chain.targetEntity, chain.targetGuid, scene);
            if (!chain.targetReferenceMigrationPending || !savedTargetGuid.empty()) {
                ObjectReference targetReference = chain.targetReference;
                targetReference.guid = savedTargetGuid;
                SceneWriteReflector chainWriter(chainTbl, &scene);
                chainWriter.ObjectReferenceField("targetReference", targetReference);
            }
            const std::string savedTargetName = SavedIKReferenceName(
                savedTargetGuid, chain.targetName,
                chain.targetReferenceMigrationPending, scene, ikReferenceGuids);
            chainTbl.insert("targetName", savedTargetName);
            chainTbl.insert("targetGuid", savedTargetGuid);

            const std::string savedPoleGuid = SavedIKReferenceGuid(
                chain.poleReference, chain.poleReferenceMigrationPending,
                chain.poleEntity, chain.poleGuid, scene);
            if (!chain.poleReferenceMigrationPending || !savedPoleGuid.empty()) {
                ObjectReference poleReference = chain.poleReference;
                poleReference.guid = savedPoleGuid;
                SceneWriteReflector chainWriter(chainTbl, &scene);
                chainWriter.ObjectReferenceField("poleReference", poleReference);
            }
            const std::string savedPoleName = SavedIKReferenceName(
                savedPoleGuid, chain.poleName,
                chain.poleReferenceMigrationPending, scene, ikReferenceGuids);
            chainTbl.insert("poleName", savedPoleName);
            chainTbl.insert("poleGuid", savedPoleGuid);
            chainTbl.insert("autoPole", chain.autoPole);
            chainsArr.push_back(std::move(chainTbl));
        }
        ikTbl.insert("chains",      std::move(chainsArr));
        goTbl.insert("IKSolverComponent", std::move(ikTbl));
    }

    if (auto* spring = go.GetComponent<SpringBoneComponent>()) {
        toml::table springTbl;
        springTbl.insert("enabled",               spring->enabled);
        springTbl.insert("simulateInEditor",      spring->simulateInEditor);
        springTbl.insert("teleportResetDistance", (double)spring->teleportResetDistance);

        toml::array chainsArr;
        for (const auto& chain : spring->chains) {
            toml::table chainTbl;
            chainTbl.insert("enabled",          chain.enabled);
            chainTbl.insert("rootBoneName",     chain.rootBoneName);
            chainTbl.insert("maxDepth",         (int64_t)chain.maxDepth);
            chainTbl.insert("stiffness",        (double)chain.stiffness);
            chainTbl.insert("damping",          (double)chain.damping);
            chainTbl.insert("gravityPower",     (double)chain.gravityPower);
            chainTbl.insert("gravityDirection", Vec3ToArr(chain.gravityDirection));
            chainTbl.insert("radius",           (double)chain.radius);
            chainTbl.insert("limitAngle",       (double)chain.limitAngle);
            chainTbl.insert("weight",           (double)chain.weight);
            chainTbl.insert("leafTailLength",   (double)chain.leafTailLength);
            chainsArr.push_back(std::move(chainTbl));
        }
        springTbl.insert("chains", std::move(chainsArr));

        toml::array collidersArr;
        for (const auto& collider : spring->colliders) {
            toml::table colliderTbl;
            colliderTbl.insert("enabled",    collider.enabled);
            colliderTbl.insert("boneName",   collider.boneName);
            colliderTbl.insert("shape",      (int64_t)collider.shape);
            colliderTbl.insert("offset",     Vec3ToArr(collider.offset));
            colliderTbl.insert("tailOffset", Vec3ToArr(collider.tailOffset));
            colliderTbl.insert("radius",     (double)collider.radius);
            collidersArr.push_back(std::move(colliderTbl));
        }
        springTbl.insert("colliders", std::move(collidersArr));

        goTbl.insert("SpringBoneComponent", std::move(springTbl));
    }

    WriteComponentReflected<RagdollComponent>(go, goTbl, "RagdollComponent");
}

} // namespace fbzz::scene::scene_codec
