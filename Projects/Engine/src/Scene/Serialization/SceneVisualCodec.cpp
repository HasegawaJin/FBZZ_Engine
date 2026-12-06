/// @file    SceneVisualCodec.cpp
/// @brief   ライト・材質・カメラ・LOD・粒子など描画系 Component の TOML 復元。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneVisualCodec.hpp"
#include "SceneCodecSupport.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/VFX/MeshTrailComponent.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Rendering/PostProcessVolumeComponent.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Environment/SunMoonRenderer.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterAssetCodec.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include "SceneFlowFieldCodec.hpp"

namespace fbzz::scene::scene_codec {

using util::ArrToQuat;
using util::ArrToVec3;
using util::ArrToVec4;
using util::Vec3ToArr;
using util::Vec4ToArr;

void ReadLightComponent(GameObject& go, const toml::table& goTbl)
{
    const auto* lightTbl = goTbl["LightComponent"].as_table();
    if (lightTbl == nullptr) {
        return;
    }

    LightComponent light{};
    if (const auto* typeStr = (*lightTbl)["type"].as_string()) {
        static constexpr std::string_view kTypeNames[] = {
            "Directional", "Point", "Spot", "Area", "Sphere", "Tube" };
        constexpr int kTypeCount = 6;
        toml::table migrated = *lightTbl;
        int index = 0;
        for (int i = 0; i < kTypeCount; ++i) {
            if (kTypeNames[i] == typeStr->get()) { index = i; break; }
        }
        migrated.insert_or_assign("type", index);
        DeserializeReflected(migrated, light);
    } else {
        DeserializeReflected(*lightTbl, light);
    }
    go.AddComponent<LightComponent>(light);
}

MaterialComponent ReadMaterialComponent(const toml::table& matTbl)
{
    MaterialComponent material;
    material.SetEnabled(matTbl["enabled"].value_or(true));
    material.SetVisible(matTbl["visible"].value_or(true));
    material.SetMaterialPath(matTbl["material"].value_or(std::string{}));
    if (!material.GetMaterialPath().empty()) {
        (void)material.EnsureMaterialAsset();
    }
    if (const auto* slots = matTbl["slots"].as_array()) {
        for (const auto& node : *slots) {
            const auto* table = node.as_table();
            if (!table) {
                continue;
            }
            const size_t index = material.SlotCount();
            material.ResizeSlots(index + 1u);
            auto& slot = material.RawSlotAt(index);
            slot.SetMaterialPath((*table)["material"].value_or(std::string{}));
            slot.SetVisible((*table)["visible"].value_or(true));
            if (!slot.GetMaterialPath().empty()) {
                (void)material.EnsureRawMaterialAsset(index);
            }
        }
    }
    return material;
}

LODGroupComponent ReadLODGroupComponent(const toml::table& lodTable)
{
    LODGroupComponent lodGroup{};
    lodGroup.fadeDuration = 0.0f;
    SceneReadReflector reflector(lodTable);
    lodGroup.Reflect(reflector);
    if (const auto* levels = lodTable["levels"].as_array()) {
        for (const auto& levelNode : *levels) {
            const auto* levelTable = levelNode.as_table();
            if (!levelTable) {
                continue;
            }
            LODLevel level{};
            level.screenRelativeHeight = static_cast<float>(
                (*levelTable)["screenRelativeHeight"].value_or(0.5));
            if (const auto* renderers = (*levelTable)["renderers"].as_array()) {
                for (const auto& rendererNode : *renderers) {
                    LODRendererReference reference{};
                    reference.instanceId = rendererNode.value_or(std::string{});
                    level.renderers.push_back(std::move(reference));
                }
            }
            lodGroup.levels.push_back(std::move(level));
        }
    }
    return lodGroup;
}

void ReadParticleEmitter(GameObject& go, const toml::table& object)
{
    const auto* table = object["ParticleEmitter"].as_table();
    if (!table) {
        return;
    }

    ParticleEmitter emitter{};
    asset::DeserializeParticleEmitterSettings(*table, emitter.settings);

    // シーンではキー配列の有無にかかわらず、現行形式の整数を旧形式の平坦なキーより優先する。
    auto space = (*table)["colorGradient"]["space"].value<int64_t>();
    if (!space) {
        space = (*table)["gradientColorSpace"].value<int64_t>();
    }
    if (space) {
        emitter.settings.colorGradient.colorSpace = static_cast<ParticleColorSpace>(
            std::clamp(*space, int64_t{0}, static_cast<int64_t>(ParticleColorSpace::Oklab)));
    }

    // 確定済みの色空間で実行時グラデーションを初期化し、保存されていた再生状態を戻す。
    const bool playing = emitter.settings.playing;
    emitter.ResetPlayback();
    emitter.settings.playing = playing;
    go.AddComponent<ParticleEmitter>(std::move(emitter));
}

void ReadVisualComponents(GameObject& go, const toml::table& object, Scene& scene, renderer::ResourceManager* resources)
{
    if (auto* tfTbl = object["transform"].as_table()) {
        auto& t = go.transform;
        t.position = ArrToVec3(((*tfTbl)["position"].as_array()
                          ? (*tfTbl)["position"].as_array()
                          : (*tfTbl)["localPosition"].as_array()));
        t.rotation = ArrToQuat(((*tfTbl)["rotation"].as_array()
                          ? (*tfTbl)["rotation"].as_array()
                          : (*tfTbl)["localRotation"].as_array()));
        t.scale     = ArrToVec3(((*tfTbl)["scale"].as_array() ? (*tfTbl)["scale"].as_array() : (*tfTbl)["localScale"].as_array()), { 1.0f, 1.0f, 1.0f });
    }

    if (auto* mrTbl = object["MeshRenderer"].as_table()) {
        MeshRenderer mr{};
        mr.meshPath = (*mrTbl)["mesh"].value_or(std::string{});
        mr.enabled  = (*mrTbl)["enabled"].value_or(true);
        // 既存シーンにキーが無い場合は true (従来どおり全メッシュが影を落とす)。
        mr.castShadows = (*mrTbl)["castShadows"].value_or(true);
        mr.bakeStaticShadow = (*mrTbl)["bakeStaticShadow"].value_or(false);
        mr.directLightmap = (*mrTbl)["directLightmap"].value_or(std::string{});

        if (!mr.meshPath.empty()) {
            mr.mesh = ResolveMesh(mr.meshPath, resources);
            if (resources && !mr.mesh)
                FBZZ_LOG_WARN("SceneSerializer: failed to resolve mesh '%s'", mr.meshPath.c_str());
        }
        go.AddComponent<MeshRenderer>(std::move(mr));
    }

    if (auto* matTbl = object["MaterialComponent"].as_table()) {
        go.AddComponent<MaterialComponent>(ReadMaterialComponent(*matTbl));
    }

    if (auto* decalTbl = object["DecalComponent"].as_table()) {
        DecalComponent decal{};
        decal.enabled         = (*decalTbl)["enabled"].value_or(true);
        decal.materialPath    = (*decalTbl)["material"].value_or(std::string{});
        decal.albedoTexPath   = (*decalTbl)["albedoTex"].value_or(std::string{});
        decal.normalTexPath   = (*decalTbl)["normalTex"].value_or(std::string{});
        decal.emissiveTexPath = (*decalTbl)["emissiveTex"].value_or(std::string{});

        const math::Vector4 albedo = ArrToVec4(
            (*decalTbl)["albedo"].as_array(),
            { 1.0f, 1.0f, 1.0f, 1.0f });
        decal.albedoColor[0] = albedo.x;
        decal.albedoColor[1] = albedo.y;
        decal.albedoColor[2] = albedo.z;
        decal.albedoColor[3] = albedo.w;

        decal.normalStrength = (float)(*decalTbl)["normalStrength"].value_or(1.0);
        decal.angleFadeStrength = (float)(*decalTbl)["angleFadeStrength"].value_or(1.0);
        decal.angleFadeDegrees  = (float)(*decalTbl)["angleFadeDegrees"].value_or(70.0);

        const math::Vector3 emissive = ArrToVec3(
            (*decalTbl)["emissiveColor"].as_array(),
            { 1.0f, 1.0f, 1.0f });
        decal.emissiveColor[0] = emissive.x;
        decal.emissiveColor[1] = emissive.y;
        decal.emissiveColor[2] = emissive.z;
        decal.emissiveScale    = (float)(*decalTbl)["emissiveScale"].value_or(0.0);

        decal.lifetime          = (float)(*decalTbl)["lifetime"].value_or(-1.0);
        decal.fadeTime          = (float)(*decalTbl)["fadeTime"].value_or(1.0);
        decal.fadeInTime        = (float)(*decalTbl)["fadeInTime"].value_or(0.0);
        decal.age               = (float)(*decalTbl)["age"].value_or(0.0);
        decal.frameCount        = (int)(*decalTbl)["frameCount"].value_or((int64_t)0);
        decal.framesPerRow      = (int)(*decalTbl)["framesPerRow"].value_or((int64_t)1);
        decal.frameRate         = (float)(*decalTbl)["frameRate"].value_or(0.0);
        decal.frameLoop         = (*decalTbl)["frameLoop"].value_or(false);
        decal.sortOrder         = (int)(*decalTbl)["sortOrder"].value_or((int64_t)0);
        decal.receiverLayerMask = static_cast<fbzz::LayerMask>(
            static_cast<uint32_t>((*decalTbl)["receiverLayerMask"].value_or((int64_t)fbzz::Layer::Everything)));
        go.AddComponent<DecalComponent>(std::move(decal));
    }

    ReadLightComponent(go, object);

    if (auto* ccTbl = object["CameraComponent"].as_table()) {
        CameraComponent cc{};
        cc.fovY    = (float)(*ccTbl)["fovY"].value_or(60.0);
        cc.aspectRatio = (float)(*ccTbl)["aspectRatio"].value_or(16.0 / 9.0);
        cc.nearZ   = (float)(*ccTbl)["nearZ"].value_or(0.1);
        cc.farZ    = (float)(*ccTbl)["farZ"].value_or(static_cast<double>(cc.farZ));
        cc.isMain  = (*ccTbl)["isMain"].value_or(true);
        cc.enabled = (*ccTbl)["enabled"].value_or(true);
        cc.cullingMask = (fbzz::LayerMask)(*ccTbl)["cullingMask"].value_or((int64_t)fbzz::Layer::Everything);
        // 既定値は「これまでの挙動」= 両方有効・余白なし。旧シーンを読んでも絵は変わらない。
        cc.frustumCulling   = (*ccTbl)["frustumCulling"].value_or(true);
        // 既定はコンポーネント側と揃える (未記載の古いシーンも無効で読む)。
        cc.occlusionCulling = (*ccTbl)["occlusionCulling"].value_or(false);
        cc.cullingBoundsPadding = (float)(*ccTbl)["cullingBoundsPadding"].value_or(0.0);
        cc.maxDrawDistance = (float)(*ccTbl)["maxDrawDistance"].value_or(0.0);
        cc.cullDistanceSpherical = (*ccTbl)["cullDistanceSpherical"].value_or(true);
        cc.smallObjectScreenHeight = (float)(*ccTbl)["smallObjectScreenHeight"].value_or(0.0);
        // 未記載の旧シーンはこれまでの背景色のまま読む (絵が変わらない)。
        cc.backgroundColor = ArrToVec4((*ccTbl)["backgroundColor"].as_array(),
                                       renderer::kDefaultBackgroundColor);
        {
            int clearMode = (int)(*ccTbl)["clearMode"].value_or((int64_t)0);
            clearMode = clearMode < 0 ? 0 : (clearMode > 1 ? 1 : clearMode);
            cc.clearMode = static_cast<renderer::CameraClearMode>(clearMode);
        }
        // 要素数が足りない / 多い旧データでも壊れないよう、書ける範囲だけ読む。
        if (const auto* layerArr = (*ccTbl)["layerCullDistances"].as_array()) {
            const size_t count =
                (std::min)(layerArr->size(), (size_t)kCullLayerCount);
            for (size_t i = 0; i < count; ++i) {
                cc.layerCullDistances[i] = (float)(*layerArr)[i].value_or(0.0);
            }
        }
        go.AddComponent<CameraComponent>(cc);
    }

    // LOD の切替距離は専用形式で読み、中心となる個体の参照は全個体の生成後に復元する。
    if (const auto* lodTable = object["LODGroupComponent"].as_table()) {
        go.AddComponent<LODGroupComponent>(ReadLODGroupComponent(*lodTable));
    }

    ReadComponentReflected<EnvironmentLightComponent>(go, object, "EnvironmentLightComponent");

    ReadComponentReflected<ReflectionProbeComponent>(go, object, "ReflectionProbeComponent");

    // PostProcessVolumeComponent — pp サブテーブルから PostProcessSettings を復元する。
    ReadComponentReflected<PostProcessVolumeComponent>(go, object, "PostProcessVolumeComponent");

    ReadParticleEmitter(go, object);

    // 流れの場 (旧 WindZoneComponent と旧フラット形式もここで吸収する)
    scene_codec::ReadFlowFieldComponent(go, object, scene.Environment());

    ReadComponentReflected<TrailComponent>(go, object, "TrailComponent");

    ReadComponentReflected<MeshTrailComponent>(go, object, "MeshTrailComponent");
}

void WriteVisualComponents(GameObject& go, toml::table& goTbl, Scene& scene)
{
    if (auto* mr = go.GetComponent<MeshRenderer>(); mr) {
        if (mr->mesh && mr->meshPath.empty())
            FBZZ_LOG_WARN("SceneSerializer: MeshRenderer '%s' has mesh but no meshPath; it cannot be restored", go.name.c_str());
        toml::table mrTbl;
        mrTbl.insert("mesh",        mr->meshPath);
        mrTbl.insert("enabled",     mr->enabled);
        mrTbl.insert("castShadows", mr->castShadows);
        mrTbl.insert("bakeStaticShadow", mr->bakeStaticShadow);
        if (!mr->directLightmap.empty()) {
            mrTbl.insert("directLightmap", mr->directLightmap);
        }
        goTbl.insert("MeshRenderer", std::move(mrTbl));
    }

    if (auto* mc = go.GetComponent<MaterialComponent>(); mc) {
        toml::table matTbl;
        matTbl.insert("material", mc->GetMaterialPath());
        matTbl.insert("enabled",  mc->IsEnabled());
        matTbl.insert("visible",  mc->IsVisible());
        // submesh 1 以降のマテリアルスロット。単一マテリアルのオブジェクトでは
        // 空配列を書かず、既存シーンの diff を増やさない。
        if (mc->SlotCount() > 1u) {
            toml::array slotArr;
            for (size_t index = 1; index < mc->SlotCount(); ++index) {
                const auto& slot = mc->RawSlotAt(index);
                toml::table slotTbl;
                slotTbl.insert("material", slot.GetMaterialPath());
                slotTbl.insert("visible",  slot.IsVisible());
                slotArr.push_back(std::move(slotTbl));
            }
            matTbl.insert("slots", std::move(slotArr));
        }
        goTbl.insert("MaterialComponent", std::move(matTbl));
    }

    if (auto* decal = go.GetComponent<DecalComponent>()) {
        toml::table decalTbl;
        decalTbl.insert("enabled",           decal->enabled);
        decalTbl.insert("material",          decal->materialPath);
        decalTbl.insert("albedoTex",         decal->albedoTexPath);
        decalTbl.insert("normalTex",         decal->normalTexPath);
        decalTbl.insert("emissiveTex",       decal->emissiveTexPath);
        decalTbl.insert("albedo",            Vec4ToArr({
            decal->albedoColor[0],
            decal->albedoColor[1],
            decal->albedoColor[2],
            decal->albedoColor[3]
        }));
        decalTbl.insert("normalStrength",    (double)decal->normalStrength);
        decalTbl.insert("angleFadeStrength", (double)decal->angleFadeStrength);
        decalTbl.insert("angleFadeDegrees",  (double)decal->angleFadeDegrees);
        decalTbl.insert("emissiveColor",     Vec3ToArr({
            decal->emissiveColor[0],
            decal->emissiveColor[1],
            decal->emissiveColor[2]
        }));
        decalTbl.insert("emissiveScale",     (double)decal->emissiveScale);
        decalTbl.insert("lifetime",          (double)decal->lifetime);
        decalTbl.insert("fadeTime",          (double)decal->fadeTime);
        decalTbl.insert("fadeInTime",        (double)decal->fadeInTime);
        decalTbl.insert("age",               (double)decal->age);
        decalTbl.insert("frameCount",        (int64_t)decal->frameCount);
        decalTbl.insert("framesPerRow",      (int64_t)decal->framesPerRow);
        decalTbl.insert("frameRate",         (double)decal->frameRate);
        decalTbl.insert("frameLoop",         decal->frameLoop);
        decalTbl.insert("sortOrder",         (int64_t)decal->sortOrder);
        decalTbl.insert("receiverLayerMask", (int64_t)decal->receiverLayerMask);
        goTbl.insert("DecalComponent", std::move(decalTbl));
    }

    WriteComponentReflected<LightComponent>(go, goTbl, "LightComponent");

    if (auto* cc = go.GetComponent<CameraComponent>()) {
        toml::table ccTbl;
        ccTbl.insert("fovY",    (double)cc->fovY);
        ccTbl.insert("aspectRatio", (double)cc->aspectRatio);
        ccTbl.insert("nearZ",   (double)cc->nearZ);
        ccTbl.insert("farZ",    (double)cc->farZ);
        ccTbl.insert("isMain",  cc->isMain);
        ccTbl.insert("enabled", cc->enabled);
        ccTbl.insert("cullingMask", (int64_t)cc->cullingMask);
        ccTbl.insert("frustumCulling", cc->frustumCulling);
        ccTbl.insert("occlusionCulling", cc->occlusionCulling);
        ccTbl.insert("cullingBoundsPadding", (double)cc->cullingBoundsPadding);
        ccTbl.insert("maxDrawDistance", (double)cc->maxDrawDistance);
        ccTbl.insert("cullDistanceSpherical", cc->cullDistanceSpherical);
        ccTbl.insert("smallObjectScreenHeight", (double)cc->smallObjectScreenHeight);
        ccTbl.insert("backgroundColor", Vec4ToArr(cc->backgroundColor));
        ccTbl.insert("clearMode", (int64_t)cc->clearMode);
        // レイヤー別距離は「1 つでも設定されているとき」だけ 32 要素の配列を書く。既定
        // (全 0) のカメラすべてに 32 個のゼロが並ぶと、シーンの差分が読めなくなるため。
        {
            bool anyLayerDistance = false;
            for (int i = 0; i < kCullLayerCount; ++i)
                if (cc->layerCullDistances[i] > 0.0f) { anyLayerDistance = true; break; }
            if (anyLayerDistance) {
                toml::array layerArr;
                for (int i = 0; i < kCullLayerCount; ++i) {
                    layerArr.push_back((double)cc->layerCullDistances[i]);
                }
                ccTbl.insert("layerCullDistances", std::move(layerArr));
            }
        }
        goTbl.insert("CameraComponent", std::move(ccTbl));
    }

    if (auto* lodGroup = go.GetComponent<LODGroupComponent>()) {
        toml::table lodTbl;
        SceneWriteReflector lodWriter(lodTbl, &scene);
        lodGroup->Reflect(lodWriter);
        toml::array levelsArr;
        for (auto& level : lodGroup->levels) {
            toml::table levelTbl;
            levelTbl.insert("screenRelativeHeight", (double)level.screenRelativeHeight);
            toml::array renderersArr;
            for (auto& reference : level.renderers) {
                if (scene.IsValid(reference.entity)) {
                    if (const auto* rendererGo = scene.GetGameObject(reference.entity)) {
                        reference.instanceId = rendererGo->instanceId;
                    }
                }
                renderersArr.push_back(reference.instanceId);
            }
            levelTbl.insert("renderers", std::move(renderersArr));
            levelsArr.push_back(std::move(levelTbl));
        }
        lodTbl.insert("levels", std::move(levelsArr));
        goTbl.insert("LODGroupComponent", std::move(lodTbl));
    }

    WriteComponentReflected<EnvironmentLightComponent>(go, goTbl, "EnvironmentLightComponent");

    WriteComponentReflected<ReflectionProbeComponent>(go, goTbl, "ReflectionProbeComponent");

    // PostProcessVolumeComponent — ルック本体は .fzdata プロファイル側にあるため、
    // シーンにはボリュームの掛かり方 (参照・領域・優先度) だけを保存する。
    WriteComponentReflected<PostProcessVolumeComponent>(go, goTbl, "PostProcessVolumeComponent");

    // ParticleEmitter。表を手書きで二重管理すると、.vfx 側にだけ項目が足されて
    // シーン直置きの Emitter が Play 往復で既定値へ戻る。コーデックへ委譲する。
    if (auto* pe = go.GetComponent<ParticleEmitter>()) {
        goTbl.insert("ParticleEmitter", asset::SerializeParticleEmitterSettings(pe->settings));
    }

    // FlowField (読み込みは旧 ForceField / ParticleForceField / WindZoneComponent も受ける)
    WriteComponentReflected<FlowField>(go, goTbl, "FlowField");

    WriteComponentReflected<TrailComponent>(go, goTbl, "TrailComponent");

    WriteComponentReflected<MeshTrailComponent>(go, goTbl, "MeshTrailComponent");
}

void WriteSkyComponents(GameObject& go, toml::table& goTbl)
{
    WriteComponentReflected<SkyRenderer>(go, goTbl, "SkyRenderer");

    WriteComponentReflected<SunMoonRenderer>(go, goTbl, "SunMoonRenderer");

    WriteComponentReflected<VolumetricCloudComponent>(go, goTbl, "VolumetricCloudComponent");
}

} // namespace fbzz::scene::scene_codec
