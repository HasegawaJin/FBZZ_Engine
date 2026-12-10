/// @file    SceneAnimationCodec.cpp
/// @brief   スケルトンと Animator の TOML 保存・復元。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "SceneAnimationCodec.hpp"
#include <Engine/Asset/Animation/Controllers/AnimatorControllerToml.hpp>

#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::scene::scene_codec {

namespace {

/// @brief アニメーターのパラメーターを表へ書く。
void WriteAnimatorParameters(const AnimatorComponent& anim, toml::table& animTbl)
{
    // パラメーターとレイヤーを書き、ベースレイヤーのマスクを書く。
    toml::array paramsArr;
    for (const auto& p : anim.parameters) {
        toml::table pTbl;
        pTbl.insert("name",       p.name);
        pTbl.insert("type",       (int64_t)p.type);
        pTbl.insert("floatValue", (double)p.floatValue);
        pTbl.insert("intValue",   (int64_t)p.intValue);
        // 読み込み直後の意図しない遷移を防ぐため、Trigger の発火状態は保存しない。
        pTbl.insert(
            "boolValue",
            p.type == ParamType::Trigger ? false : p.boolValue);
        paramsArr.push_back(std::move(pTbl));
    }
    animTbl.insert("parameters", std::move(paramsArr));

}

/// @brief アニメーターのレイヤー (マスク・加算の基準・リターゲット対応) を表へ書く。
void WriteAnimatorLayers(const AnimatorComponent& anim, toml::table& animTbl)
{
    toml::array layersArr;
    for (const auto& layer : anim.layers) {
        toml::table layerTbl;
        layerTbl.insert("name", layer.name);
        layerTbl.insert("weight", (double)layer.weight);
        layerTbl.insert("mode", (int64_t)layer.mode);
        layerTbl.insert("enabled", layer.enabled);
        // レイヤーの遷移グラフは .animcontroller が保持する。
        layerTbl.insert("maskPath", layer.mask.path);
        toml::table additiveRef;
        additiveRef.insert("sourcePath", layer.additiveReference.sourcePath);
        additiveRef.insert("clipName", layer.additiveReference.clipName);
        additiveRef.insert("time", (double)layer.additiveReference.time);
        layerTbl.insert("additiveReference", std::move(additiveRef));
        toml::array mappings;
        for (const auto& mapping : layer.retargetMappings) {
            toml::table mappingTbl;
            mappingTbl.insert("sourcePath", mapping.sourcePath);
            mappingTbl.insert("targetPath", mapping.targetPath);
            mappingTbl.insert("translationScale", (double)mapping.translationScale);
            toml::array rotation;
            rotation.push_back((double)mapping.rotationOffset.x);
            rotation.push_back((double)mapping.rotationOffset.y);
            rotation.push_back((double)mapping.rotationOffset.z);
            rotation.push_back((double)mapping.rotationOffset.w);
            mappingTbl.insert("rotationOffset", std::move(rotation));
            mappings.push_back(std::move(mappingTbl));
        }
        layerTbl.insert("retargetMappings", std::move(mappings));
        layersArr.push_back(std::move(layerTbl));
    }
    animTbl.insert("layers", std::move(layersArr));

}

/// @brief SkinnedMeshRenderer をサブメッシュの指定と共有スケルトンの起点つきで表へ書く。
void WriteSkinnedMeshRenderer(GameObject& go, toml::table& goTbl, Scene& scene)
{
    if (auto* smr = go.GetComponent<SkinnedMeshRenderer>()) {
        toml::table smrTbl;
        smrTbl.insert("enabled",     smr->enabled);
        smrTbl.insert("castShadows", smr->castShadows);
        smrTbl.insert("modelPath",   smr->modelPath);
        // サブメッシュの指定を省いた場合はモデル全体を描く。
        if (!smr->submeshIndices.empty()) {
            toml::array submeshes;
            for (const uint32_t index : smr->submeshIndices) {
                submeshes.push_back(static_cast<int64_t>(index));
            }
            smrTbl.insert("submeshIndices", std::move(submeshes));
        }
        // 共有スケルトンが子孫の外にある構成に備え、起点の GUID と旧形式用の名前を残す。
        if (smr->skeletonRootEntity.IsValid()) {
            if (auto* skeletonRoot = scene.GetGameObject(smr->skeletonRootEntity)) {
                smrTbl.insert("skeletonRootGuid", skeletonRoot->instanceId);
                smrTbl.insert("skeletonRootName", skeletonRoot->name);
            }
        }
        goTbl.insert("SkinnedMeshRenderer", std::move(smrTbl));
    }
}

/// @brief BoneComponent をボーンの番号と、スキンメッシュの持ち主の GUID つきで表へ書く。
void WriteBoneComponent(GameObject& go, toml::table& goTbl, Scene& scene)
{
    if (auto* bone = go.GetComponent<BoneComponent>()) {
        toml::table boneTbl;
        boneTbl.insert("boneName",  bone->boneName);
        boneTbl.insert("nodeIndex", (int64_t)bone->nodeIndex);
        boneTbl.insert("boneIndex", (int64_t)bone->boneIndex);
        boneTbl.insert("generated", bone->generated);
        // 改名後も参照を保つ GUID と、旧形式用の名前を保存する。
        std::string ownerName;
        std::string ownerGuid;
        if (bone->skinnedMeshEntity.IsValid())
            if (auto* owner = scene.GetGameObject(bone->skinnedMeshEntity)) {
                ownerName = owner->name;
                ownerGuid = owner->instanceId;
            }
        boneTbl.insert("skinnedMeshOwner",     ownerName);
        boneTbl.insert("skinnedMeshOwnerGuid", ownerGuid);
        goTbl.insert("BoneComponent", std::move(boneTbl));
    }
}

/// @brief AnimatorComponent の再生・ステート・パラメーター・レイヤーを表へ書く。
void WriteAnimatorComponent(GameObject& go, toml::table& goTbl)
{
    if (auto* anim = go.GetComponent<AnimatorComponent>()) {
        // アニメーターの再生・ベイク・LOD・ルートモーションの設定を書く。
        toml::table animTbl;
        animTbl.insert("speed",     (double)anim->speed);
        animTbl.insert("enabled",   anim->enabled);
        animTbl.insert("playing",   anim->playing);
        animTbl.insert("externalPose", anim->externalPose);
        animTbl.insert("poseLodEnabled", anim->poseLodEnabled);
        animTbl.insert("boneBakeMode", (int64_t)anim->boneBakeMode);
        animTbl.insert("boneBakeSampleRate", (double)anim->boneBakeSampleRate);
        animTbl.insert("boneBakeMinDistance", (double)anim->boneBakeMinDistance);
        animTbl.insert("boneBakeRequireCpuBones", anim->boneBakeRequireCpuBones);
        animTbl.insert("poseLodNearDistance", (double)anim->poseLodNearDistance);
        animTbl.insert("poseLodFarDistance", (double)anim->poseLodFarDistance);
        animTbl.insert("poseLodMidInterval", (double)anim->poseLodMidInterval);
        animTbl.insert("poseLodFarInterval", (double)anim->poseLodFarInterval);
        animTbl.insert("rootMotionMode",     (int64_t)anim->rootMotion.mode);
        animTbl.insert("rootMotionSource",   (int64_t)anim->rootMotion.source);
        animTbl.insert("rootMotionPoseMode", (int64_t)anim->rootMotion.poseMode);
        animTbl.insert("rootMotionNodeName", anim->rootMotion.nodeName);
        animTbl.insert("rootMotionTarget",   anim->rootMotion.targetPath);
        animTbl.insert("rootMotionApplyXZ",  (int64_t)anim->rootMotion.applyXZ);
        animTbl.insert("rootMotionApplyY",   (int64_t)anim->rootMotion.applyY);
        animTbl.insert("rootMotionApplyRotation",
                       (int64_t)anim->rootMotion.applyRotation);
        animTbl.insert("rootMotionPositionScale",
                       (double)anim->rootMotion.positionScale);
        animTbl.insert("rootMotionRotationScale",
                       (double)anim->rootMotion.rotationScale);
        // コントローラーの参照と、既定の状態を書く。
        animTbl.insert("controllerPath", anim->controllerPath);

        animTbl.insert("defaultStateName", anim->defaultStateName);

        toml::array statesArr;
        // 状態を 1 つずつ書く。
        for (const auto& state : anim->states) {
            statesArr.push_back(asset::animator_toml::WriteState(state));
        }
        animTbl.insert("states", std::move(statesArr));
        animTbl.insert("anyStateTransitions", asset::animator_toml::WriteTransitions(anim->anyStateTransitions));

        WriteAnimatorParameters(*anim, animTbl);

        WriteAnimatorLayers(*anim, animTbl);
        animTbl.insert("baseLayerMaskPath", anim->baseLayerMask.path);

        goTbl.insert("AnimatorComponent", std::move(animTbl));
    }
}

} // namespace

void WriteSkeletonAndAnimator(GameObject& go, toml::table& goTbl, Scene& scene)
{
    WriteSkinnedMeshRenderer(go, goTbl, scene);
    WriteBoneComponent(go, goTbl, scene);
    WriteAnimatorComponent(go, goTbl);

}

void ReadSkeletonComponents(GameObject& go, const toml::table& object, bool passiveScripts)
{
    if (auto* smrTbl = object["SkinnedMeshRenderer"].as_table()) {
        SkinnedMeshRenderer smr{};
        smr.enabled     = (*smrTbl)["enabled"].value_or(true);
        smr.castShadows = (*smrTbl)["castShadows"].value_or(true);
        smr.modelPath   = (*smrTbl)["modelPath"].value_or(std::string{});
        if (!smr.modelPath.empty() && !passiveScripts) {
            smr.model = asset::AssetManager::LoadAndGet<asset::Model>(smr.modelPath);
            if (!smr.model)
                FBZZ_LOG_WARN("SceneSerializer: failed to load SkinnedMeshRenderer model '%s'", smr.modelPath.c_str());
        }
        // 無い / 空なら submeshIndices は空のまま = モデル全体を描く。
        if (auto* submeshes = (*smrTbl)["submeshIndices"].as_array()) {
            smr.submeshIndices.reserve(submeshes->size());
            for (const auto& node : *submeshes)
                if (const auto value = node.value<int64_t>(); value && *value >= 0) {
                    smr.submeshIndices.push_back(static_cast<uint32_t>(*value));
                }
        }
        go.AddComponent<SkinnedMeshRenderer>(std::move(smr));
    }

    if (auto* boneTbl = object["BoneComponent"].as_table()) {
        BoneComponent bone{};
        bone.boneName  = (*boneTbl)["boneName"].value_or(std::string{});
        bone.nodeIndex = (int)(*boneTbl)["nodeIndex"].value_or((int64_t)-1);
        bone.boneIndex = (int)(*boneTbl)["boneIndex"].value_or((int64_t)-1);
        bone.generated = (*boneTbl)["generated"].value_or(true);
        go.AddComponent<BoneComponent>(std::move(bone));
    }
}

namespace {

/// @brief アニメーターの再生の基本設定 (速度・有効・外部姿勢) とボーンベイク、姿勢更新の LOD を読む。キーが無いときは既定値を使う。
void ReadAnimatorPlayback(AnimatorComponent& anim, const toml::table& animTbl)
{
    anim.speed     = (float)animTbl["speed"].value_or(1.0);
    anim.enabled   = animTbl["enabled"].value_or(true);
    anim.playing   = animTbl["playing"].value_or(true);
    anim.externalPose = animTbl["externalPose"].value_or(false);
    anim.boneBakeMode = (int)animTbl["boneBakeMode"].value_or((int64_t)BoneBakeMode::LEGACY);
    anim.boneBakeSampleRate = (float)animTbl["boneBakeSampleRate"].value_or(60.0);
    anim.boneBakeMinDistance = (float)animTbl["boneBakeMinDistance"].value_or(20.0);
    anim.boneBakeRequireCpuBones = animTbl["boneBakeRequireCpuBones"].value_or(true);
    if (!anim.SetUpdateLod(animTbl["poseLodEnabled"].value_or(false),
        (float)animTbl["poseLodNearDistance"].value_or(20.0),
        (float)animTbl["poseLodFarDistance"].value_or(60.0),
        (float)animTbl["poseLodMidInterval"].value_or(1.0 / 30.0),
        (float)animTbl["poseLodFarInterval"].value_or(1.0 / 15.0))) {
        core::Logger::Warn("SceneSerializer: invalid Animator update LOD; using full-rate defaults");
    }

}

/// @brief ルートモーションの設定 (モード・取得元・軸ごとの上書き・倍率) を読む。
void ReadAnimatorRootMotion(AnimatorComponent& anim, const toml::table& animTbl)
{
    // ルートモーションの設定 (モード・取得元・軸ごとの上書き・倍率) を読む。
    const auto readEnum = [&animTbl](const char* key, int fallback) {
        return (int)animTbl[key].value_or((int64_t)fallback);
    };
    anim.rootMotion.mode = (RootMotionMode)readEnum(
        "rootMotionMode",
        (int)RootMotionMode::None);
    anim.rootMotion.source = (RootMotionSource)readEnum(
        "rootMotionSource", (int)RootMotionSource::ClipDefined);
    anim.rootMotion.poseMode = (RootMotionPoseMode)readEnum(
        "rootMotionPoseMode", (int)RootMotionPoseMode::Strip);
    anim.rootMotion.nodeName =
        animTbl["rootMotionNodeName"].value_or(std::string{});
    anim.rootMotion.targetPath =
        animTbl["rootMotionTarget"].value_or(std::string{});
    anim.rootMotion.applyXZ = (RootMotionAxisOverride)readEnum(
        "rootMotionApplyXZ", (int)RootMotionAxisOverride::UseClip);
    anim.rootMotion.applyY = (RootMotionAxisOverride)readEnum(
        "rootMotionApplyY", (int)RootMotionAxisOverride::UseClip);
    anim.rootMotion.applyRotation = (RootMotionAxisOverride)readEnum(
        "rootMotionApplyRotation", (int)RootMotionAxisOverride::UseClip);
    anim.rootMotion.positionScale =
        (float)animTbl["rootMotionPositionScale"].value_or(1.0);
    anim.rootMotion.rotationScale =
        (float)animTbl["rootMotionRotationScale"].value_or(1.0);

}

/// @brief アニメーターのパラメーターを読む。トリガーは保存値に関わらず未発火から始める。
void ReadAnimatorParameters(AnimatorComponent& anim, const toml::table& animTbl)
{
    // パラメーターを読む。トリガーは保存値に関わらず未発火から始める。
    if (const auto* paramsArr = animTbl["parameters"].as_array()) {
        for (const auto& pElem : *paramsArr) {
            const auto* pTbl = pElem.as_table();
            if (!pTbl) {
                continue;
            }
            AnimatorParameter p{};
            p.name       = (*pTbl)["name"].value_or(std::string{});
            p.type       = (ParamType)(*pTbl)["type"].value_or((int64_t)0);
            p.floatValue = (float)(*pTbl)["floatValue"].value_or(0.0);
            p.intValue   = (int)(*pTbl)["intValue"].value_or((int64_t)0);
            p.boolValue  = (*pTbl)["boolValue"].value_or(false);
            // 旧 Scene に残った Trigger=true もランタイム初期値にはしない。
            if (p.type == ParamType::Trigger) {
                p.boolValue = false;
            }
            anim.parameters.push_back(std::move(p));
        }
    }

}

/// @brief レイヤーのリターゲットのボーン対応を読む。
void ReadRetargetMappings(AnimationLayer& layer, const toml::table& layerTbl)
{
    // リターゲットのボーン対応を読む。
    if (const auto* mappings = layerTbl["retargetMappings"].as_array()) {
        for (const auto& mappingElem : *mappings) {
            const auto* mappingTbl = mappingElem.as_table();
            if (!mappingTbl) {
                continue;
            }
            RetargetBoneMapping mapping{};
            mapping.sourcePath =
                (*mappingTbl)["sourcePath"].value_or(std::string{});
            mapping.targetPath =
                (*mappingTbl)["targetPath"].value_or(std::string{});
            mapping.translationScale =
                (float)(*mappingTbl)["translationScale"].value_or(1.0);
            if (const auto* rotation =
                    (*mappingTbl)["rotationOffset"].as_array();
                rotation && rotation->size() >= 4) {
                mapping.rotationOffset = {
                    (float)(*rotation)[0].value_or(0.0),
                    (float)(*rotation)[1].value_or(0.0),
                    (float)(*rotation)[2].value_or(0.0),
                    (float)(*rotation)[3].value_or(1.0)
                };
            }
            layer.retargetMappings.push_back(std::move(mapping));
        }
    }

}

/// @brief レイヤー (名前・重み・モード・マスク・加算の基準・リターゲットの対応) を読む。
void ReadAnimatorLayers(AnimatorComponent& anim, const toml::table& animTbl)
{
    // レイヤー (名前・重み・モード・マスク・加算の基準・リターゲットの対応) を読む。
    if (const auto* layersArr = animTbl["layers"].as_array()) {
        // レイヤーを 1 つずつ読む。名前・重み・モード・マスクを読み、足し算の基準も読む。
        for (const auto& layerElem : *layersArr) {
            const auto* layerTbl = layerElem.as_table();
            if (!layerTbl) {
                continue;
            }
            AnimationLayer layer{};
            layer.name = (*layerTbl)["name"].value_or(std::string{"Layer"});
            layer.weight = (float)(*layerTbl)["weight"].value_or(1.0);
            layer.mode = (AnimationLayerMode)(*layerTbl)["mode"].value_or((int64_t)0);
            layer.enabled = (*layerTbl)["enabled"].value_or(true);
            layer.mask.path = (*layerTbl)["maskPath"].value_or(std::string{});
            if (const auto* additiveRef = (*layerTbl)["additiveReference"].as_table()) {
                layer.additiveReference.sourcePath =
                    (*additiveRef)["sourcePath"].value_or(std::string{});
                layer.additiveReference.clipName =
                    (*additiveRef)["clipName"].value_or(std::string{});
                layer.additiveReference.time =
                    (float)(*additiveRef)["time"].value_or(0.0);
            }
            ReadRetargetMappings(layer, *layerTbl);
            anim.layers.push_back(std::move(layer));
        }
    }

}

} // namespace

void ReadAnimatorComponent(GameObject& go, const toml::table& object)
{
    if (auto* animTbl = object["AnimatorComponent"].as_table()) {
        AnimatorComponent anim{};
        ReadAnimatorPlayback(anim, *animTbl);

        ReadAnimatorRootMotion(anim, *animTbl);

        // コントローラーのパスと既定ステート、ステート一覧、Any ステートからの遷移を読む。
        anim.controllerPath =
            (*animTbl)["controllerPath"].value_or(std::string{});

        anim.defaultStateName = (*animTbl)["defaultStateName"].value_or(std::string{});

        if (const auto* statesArr = (*animTbl)["states"].as_array()) {
            for (const auto& stElem : *statesArr) {
                const auto* stTbl = stElem.as_table();
                if (!stTbl) {
                    continue;
                }
                anim.states.push_back(asset::animator_toml::ReadState<AnimationState>(
                    *stTbl, asset::animator_toml::InvalidEnumValues::USE_DEFAULTS));
            }
        }

        anim.anyStateTransitions = asset::animator_toml::ReadTransitions((*animTbl)["anyStateTransitions"].as_array());

        ReadAnimatorParameters(anim, *animTbl);
        ReadAnimatorLayers(anim, *animTbl);

        // 基本レイヤーのマスクを読み、読み終えたコンポーネントを追加する。
        anim.baseLayerMask.path =
            (*animTbl)["baseLayerMaskPath"].value_or(std::string{});
        go.AddComponent<AnimatorComponent>(std::move(anim));
    }
}

} // namespace fbzz::scene::scene_codec
