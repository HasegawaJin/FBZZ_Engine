/// @file    FluidAssetWriters.cpp
/// @brief   焼いたフリップブックを .mat と単層・複数層の .vfx へ書き出す。
/// @author  Hasegawa Jin
/// @date    2026-09-12
#include <Editor/Fluid/Bake/FluidAssetWriters.hpp>

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Engine/Asset/VFX/Particles/ParticleEmitterDocumentMigration.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <toml++/toml.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <locale>
#include <sstream>
#include <system_error>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {
namespace {

/// @brief 実在するアセットの GUID 参照を解決する。
bool GuidReference(const std::string& diskPath, bool allowEmpty, std::string& outReference,
                   std::string& outError, bool registerGuid = true)
{
    outError.clear();
    if (diskPath.empty()) {
        if (allowEmpty) {
            outReference.clear();
            return true;
        }
        outError = "The baked texture path is missing";
        return false;
    }
    if (!util::file_io::Exists(diskPath)) {
        outError = "The baked texture is missing: " + diskPath;
        return false;
    }
    // 仮 Bake には既存 .meta のコピーがある。これを DB に登録すると本番パスと
    // 同じ GUID の別アセットと誤判定されるので、既存 GUID は sidecar から読む。
    std::string guid;
    std::string metaText;
    if (util::file_io::ReadText(asset::MetaSidecarPath(diskPath), metaText)) {
        std::istringstream stream(metaText);
        const auto parsed = toml::parse(stream);
        if (parsed) {
            guid = parsed.table()["meta"]["guid"].value_or(std::string{});
        }
    }
    if (guid.empty()) guid = registerGuid ? asset::AssetDatabase::GuidFromPath(diskPath)
                                         : asset::AssetDatabase::EnsureGuidMetaUnindexed(diskPath);
    if (!guid.empty()) {
        outReference = std::string(asset::AssetDatabase::kGuidPrefix) + guid;
        return true;
    }
    outError = "Cannot save the asset GUID: " + diskPath;
    return false;
}

std::string PreferPngSibling(const std::string& bakedPath)
{
    std::filesystem::path pngPath = util::path_util::FromUtf8(bakedPath);
    const std::string extension = pngPath.extension().string();
    if (asset::ClassifyAssetExtension(extension) != asset::AssetKind::CompressedTexture) {
        return bakedPath;
    }
    pngPath.replace_extension(".png");
    const std::string png = util::path_util::ToUtf8(pngPath);
    return util::file_io::Exists(png) ? png : bakedPath;
}

std::string TomlEscape(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

bool ApplyFlat(const asset::FluidBakeResult& bake, asset::MaterialAssetAuthoring& material,
               std::string& outError, bool registerGuid)
{
    std::string albedoReference;
    std::string motionReference;
    if (!GuidReference(bake.albedoPath, false, albedoReference, outError, registerGuid)
        || !GuidReference(bake.motionVectorPath, true, motionReference, outError, registerGuid)) {
        return false;
    }

    material.renderPath = asset::RenderPath::Particle;
    material.blendMode  = bake.blendMode;
    material.textures["albedo"] = std::move(albedoReference);
    if (!motionReference.empty()) {
        material.textures["tex5"] = std::move(motionReference);
    } else {
        material.textures.erase("tex5");
    }

    asset::ParticleFlipbookSettings& flipbook = material.particle.flipbook;
    flipbook.spriteColumns           = bake.columns;
    flipbook.spriteRows              = bake.rows;
    flipbook.spriteStartFrame        = 0;
    flipbook.spriteEndFrame          = 0;
    flipbook.spriteRandomRow         = false;
    flipbook.spriteRandomStartFrame  = false;
    flipbook.flipbookMode            = bake.flipbookMode;
    flipbook.flipbookFramesPerSecond = bake.framesPerSecond;
    flipbook.flipbookFrameBlending   = true;
    flipbook.motionVectorFlipbook    = !bake.motionVectorPath.empty();
    flipbook.motionVectorStrength    = bake.motionVectorStrength;
    material.particle.distortion     = bake.distortion;
    material.particle.emissiveScale  = bake.emissiveScale;
    material.particle.alphaSource    = scene::ParticleAlphaSource::TextureAlpha;
    material.particle.sixWayMaps = false;
    material.particle.punctualLighting = false;
    material.particle.sixWayEmissionScale = 1.0f;
    material.particle.sixWayEmissionColor = {};
    material.textures.erase("six_way_color");
    material.textures.erase("six_way_emission");
    const auto emissive = material.textures.find("emissive");
    std::string emissivePath = emissive != material.textures.end() ? emissive->second : std::string{};
    if (asset::AssetDatabase::IsGuidRef(emissivePath)) {
        emissivePath = asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(emissivePath));
    }
    if (emissive != material.textures.end()
        && (util::StringUtils::EndsWith(emissivePath, "_6wayN.dds") || util::StringUtils::EndsWith(emissivePath, "_6wayN.png"))) {
        material.textures.erase(emissive);
    }
    return true;
}

bool ApplyVolume(const FluidMaterialSource& source, asset::MaterialAssetAuthoring& material,
                 std::string& outError, bool registerGuid)
{
    const asset::VolumeFlipbookBakeResult& result = source.volume;
    const bool useSixWay = !source.volumeDistortion && !result.sixWayPositivePath.empty()
                        && !result.sixWayNegativePath.empty();
    const bool useSixWayColorMaps = useSixWay && !result.sixWayAlbedoColorPath.empty()
                                 && !result.sixWayEmissionColorPath.empty();
    const std::string albedoPath = PreferPngSibling(
        useSixWay ? result.sixWayPositivePath : result.colorPath);
    const std::string motionPath = source.volumeDistortion
        ? std::string{} : PreferPngSibling(result.motionPath);
    const std::string negativePath = useSixWay ? PreferPngSibling(result.sixWayNegativePath) : std::string{};
    const std::string sixWayColorPath = useSixWayColorMaps
        ? PreferPngSibling(result.sixWayAlbedoColorPath) : std::string{};
    const std::string sixWayEmissionPath = useSixWayColorMaps
        ? PreferPngSibling(result.sixWayEmissionColorPath) : std::string{};
    std::string albedoReference;
    std::string motionReference;
    std::string negativeReference;
    std::string sixWayColorReference;
    std::string sixWayEmissionReference;
    // 共通マップを先に解決し、有効になっている六方向用のマップだけを登録する。
    if (!GuidReference(albedoPath, false, albedoReference, outError, registerGuid)
        || !GuidReference(motionPath, true, motionReference, outError, registerGuid)) {
        return false;
    }
    if (useSixWay && !GuidReference(negativePath, false, negativeReference, outError, registerGuid)) {
        return false;
    }
    if (useSixWayColorMaps
        && (!GuidReference(sixWayColorPath, false, sixWayColorReference, outError, registerGuid)
            || !GuidReference(sixWayEmissionPath, false, sixWayEmissionReference, outError, registerGuid))) {
        return false;
    }

    material.renderPath = asset::RenderPath::Particle;
    material.textures["albedo"] = std::move(albedoReference);
    // 歪みマップは MV を焼かない。前回の MV を残すと、別の流れで warp される。
    if (!motionReference.empty()) {
        material.textures["tex5"] = std::move(motionReference);
    } else {
        material.textures.erase("tex5");
    }
    // 歪みは 2D の Distortion と同じく通常のアルファ合成で、albedo の RG を曲げる向きとして読む。
    material.blendMode = source.volumeDistortion ? renderer::BlendMode::ALPHA_BLEND
        : source.volumeFireEmission ? renderer::BlendMode::PREMULTIPLIED
        : source.volumeGlow ? renderer::BlendMode::ADDITIVE
        : useSixWay ? renderer::BlendMode::ALPHA_BLEND : renderer::BlendMode::PREMULTIPLIED;
    auto& particle = material.particle;
    particle.alphaSource = scene::ParticleAlphaSource::TextureAlpha;
    particle.flipbook.spriteColumns = result.columns;
    particle.flipbook.spriteRows = result.rows;
    particle.flipbook.spriteStartFrame = 0;
    particle.flipbook.spriteEndFrame = result.frameCount - 1;
    particle.flipbook.spriteRandomRow = false;
    particle.flipbook.spriteRandomStartFrame = false;
    // MV は spriteBlend が 0 だと一切効かない。
    particle.flipbook.flipbookFrameBlending = true;
    particle.flipbook.motionVectorFlipbook = !motionPath.empty();
    particle.flipbook.motionVectorStrength = source.volumeDistortion || result.motionPath.empty()
        ? 0.0f : result.recommendedStrength;
    particle.emissiveScale = result.suggestedEmissiveScale;
    particle.distortion = source.volumeDistortion;
    particle.sixWayEmissionScale = useSixWayColorMaps ? result.suggestedEmissiveScale : 1.0f;
    if (useSixWay) {
        // 6 方向マップを焼いたなら、色の Atlas ではなくマップで陰影を付ける (光の向きに追従する)。
        // Fire の発光マスクは煙の覆いと独立する。新しい Fire 材質だけ事前乗算へ切り替える。
        material.textures["emissive"] = std::move(negativeReference);
        particle.sixWayMaps = true;
        particle.sixWayLighting = false;
        particle.volumetric = false;
        particle.punctualLighting = true;
        particle.sixWayEmissionColor = result.sixWayEmissionColor;
        particle.emissiveScale = 1.0f;
        if (useSixWayColorMaps) {
            material.textures["six_way_color"] = std::move(sixWayColorReference);
            material.textures["six_way_emission"] = std::move(sixWayEmissionReference);
        } else {
            material.textures.erase("six_way_color");
            material.textures.erase("six_way_emission");
        }
    } else {
        particle.sixWayMaps = false;
        particle.punctualLighting = false;
        particle.sixWayEmissionColor = {};
        material.textures.erase("six_way_color");
        material.textures.erase("six_way_emission");
        // 前回 6-way で焼いた _6wayN が emissive に残ると、6-way を切った焼き直しでも光って見える。
        const auto emissive = material.textures.find("emissive");
        std::string emissivePath = emissive != material.textures.end() ? emissive->second : std::string{};
        if (asset::AssetDatabase::IsGuidRef(emissivePath)) {
            emissivePath = asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(emissivePath));
        }
        if (emissive != material.textures.end()
            && (util::StringUtils::EndsWith(emissivePath, "_6wayN.dds") || util::StringUtils::EndsWith(emissivePath, "_6wayN.png"))) {
            material.textures.erase(emissive);
        }
    }
    if (source.volumeLoops) {
        particle.flipbook.flipbookMode = scene::ParticleFlipbookMode::FramesPerSecond;
        particle.flipbook.flipbookFramesPerSecond = source.volumeFramesPerSecond;
    } else {
        particle.flipbook.flipbookMode = scene::ParticleFlipbookMode::Lifetime;
    }
    return true;
}

}

FluidMaterialSource FluidMaterialSource::FromFlat(const asset::FluidBakeResult& result)
{
    FluidMaterialSource source;
    source.kind = Kind::Flat2D;
    source.flat = result;
    return source;
}

FluidMaterialSource FluidMaterialSource::FromVolume(const asset::VolumeFlipbookBakeResult& result,
                                                    const asset::VolumeFlipbookBakeSettings& settings)
{
    FluidMaterialSource source;
    source.kind = Kind::Volume3D;
    source.volume = result;
    source.volumeLoops = asset::VolumeBakeLoops(settings);
    source.volumeFramesPerSecond = 1.0f / (std::max)(settings.source.frameDt, 1.0e-4f);
    source.volumeDistortion = settings.distortion;
    source.volumeFireEmission = settings.fireEmission;
    source.volumeGlow = settings.glowEmission;
    return source;
}

std::string SiblingMaterialPath(const std::string& fluidPath)
{
    std::filesystem::path path = util::path_util::FromUtf8(fluidPath);
    path.replace_extension(".mat");
    return util::path_util::ToUtf8(path);
}

asset::MaterialAssetAuthoring NewFluidParticleMaterial()
{
    asset::MaterialAssetAuthoring material;
    material.doubleSided = true;
    material.depthWrite  = false;
    material.renderQueue = 3000;
    material.meshType    = asset::MeshType::Surface;
    material.renderPath  = asset::RenderPath::Particle;
    return material;
}

bool ApplyFluidBakeToMaterial(const FluidMaterialSource& source, asset::MaterialAssetAuthoring& material,
                              std::string& outError, bool registerGuid)
{
    if (source.kind == FluidMaterialSource::Kind::Flat2D) {
        return ApplyFlat(source.flat, material, outError, registerGuid);
    }
    return ApplyVolume(source, material, outError, registerGuid);
}

bool WriteFluidParticleMaterial(const std::string& materialPath, const FluidMaterialSource& source,
                                bool& outCreated, std::string& outError, bool registerGuid)
{
    outCreated = false;
    bool created = false;
    asset::MaterialAssetAuthoring material;
    if (util::file_io::Exists(materialPath)) {
        // 読めない .mat を既定で上書きすると、人が手で直している途中のファイルを消す。
        if (!asset::LoadMaterialAssetFromFile(materialPath, material)) {
            outError = "Cannot load the existing material: " + materialPath;
            return false;
        }
    } else {
        material = NewFluidParticleMaterial();
        created = true;
    }
    if (!ApplyFluidBakeToMaterial(source, material, outError, registerGuid)) {
        return false;
    }
    if (!asset::SaveMaterialAssetToFile(materialPath, material)) {
        outError = "Cannot write the material: " + materialPath;
        return false;
    }
    if (registerGuid) {
        (void)asset::AssetDatabase::GuidFromPath(materialPath);
    }
    outCreated = created;
    outError.clear();
    return true;
}

std::vector<FluidEffectLayer> MakeFluidEffectLayers(FluidEffectTemplate preset)
{
    std::vector<FluidEffectLayer> layers;
    const auto add = [&](const char* name, asset::FluidPreset material, float delay, float size) {
        FluidEffectLayer layer;
        layer.name = name;
        layer.recipe = asset::MakeFluidPreset(material);
        layer.startDelay = delay;
        layer.size = size;
        // 組み合わせの初回作成は平面アトラスで揃える。各素材は後から 3D で焼き直せる。
        layer.recipe.bake.mode = fluid::FluidBakeMode::Flat2D;
        layer.recipe.output.frameSize = 128;
        layer.recipe.output.columns = 8;
        layer.recipe.output.rows = 4;
        layer.recipe.output.supersampling = 2;
        layer.recipe.output.loop = false;
        layer.recipe.output.warmup = 0.0f;
        layer.recipe.output.vectorField = false;
        layers.push_back(std::move(layer));
    };
    switch (preset) {
    case FluidEffectTemplate::LANDING:
        add("ImpactRing", asset::FluidPreset::GroundRing, 0.0f, 3.0f);
        add("Dust", asset::FluidPreset::DustBurst, 0.08f, 2.6f);
        add("AfterMist", asset::FluidPreset::ColdMist, 0.25f, 2.0f);
        break;
    case FluidEffectTemplate::CHARGE_RELEASE:
        add("Charge", asset::FluidPreset::ChargeVortex, 0.0f, 2.0f);
        add("Release", asset::FluidPreset::PlasmaBurst, 0.85f, 2.8f);
        add("Embers", asset::FluidPreset::EmberBurst, 0.95f, 2.4f);
        break;
    case FluidEffectTemplate::MAGIC_ERUPTION:
        add("Seal", asset::FluidPreset::SigilFlare, 0.0f, 2.6f);
        add("Core", asset::FluidPreset::PlasmaBurst, 0.25f, 1.8f);
        add("Mist", asset::FluidPreset::ColdMist, 0.5f, 3.0f);
        break;
    default:
        break;
    }
    return layers;
}

bool WriteLayeredFluidVfx(const std::filesystem::path& file, const std::string& rootName,
    std::span<const FluidEffectLayer> layers, std::span<const std::string> materialPaths, std::string& outError)
{
    const auto fail = [&](const std::string& message) {
        outError = message;
        return false;
    };
    std::error_code error;
    if (std::filesystem::exists(file, error) || error) {
        return fail("The existing VFX will not be overwritten: " + util::path_util::ToUtf8(file));
    }
    if (layers.empty() || layers.size() != materialPaths.size()) {
        return fail("The number of materials and layers do not match");
    }
    std::vector<std::string> materialReferences;
    materialReferences.reserve(materialPaths.size());
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const auto& layer = layers[i];
        constexpr char INVALID_LAYER[] = "A layer's time, size or position is invalid";
        if (!std::isfinite(layer.startDelay) || layer.startDelay < 0.0f) {
            return fail(INVALID_LAYER);
        }
        if (!std::isfinite(layer.size) || layer.size <= 0.0f) {
            return fail(INVALID_LAYER);
        }
        const float duration = layer.recipe.output.duration;
        if (!std::isfinite(duration) || duration <= 0.0f) {
            return fail(INVALID_LAYER);
        }
        const auto& position = layer.position;
        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
            return fail(INVALID_LAYER);
        }
        if (!util::file_io::Exists(materialPaths[i])) {
            return fail("The material is missing: " + materialPaths[i]);
        }
        std::string reference;
        if (!GuidReference(materialPaths[i], false, reference, outError)) {
            return fail(outError);
        }
        materialReferences.push_back(std::move(reference));
    }
    const std::string rootId = util::GenerateUUID();
    const auto temporary = util::path_util::FromUtf8(
        util::path_util::ToUtf8(file) + "." + rootId + ".tmp");
    std::ofstream out(temporary, std::ios::binary);
    if (!out) {
        return fail("Cannot write the VFX");
    }
    out.imbue(std::locale::classic());
    out << "[scene]\nformat_version = 1\n\n[prefab]\nformat_version = 1\nroot_count = 1\n";
    const auto node = [&](const std::string& name, const std::string& id, const std::string& parent,
                          const std::string& parentId, const math::Vector3& position) {
        out << "\n[[gameobjects]]\nname = \"" << TomlEscape(name) << "\"\ninstanceId = \"" << id
            << "\"\nactive = true\ntag = \"Untagged\"\nlayer = 0\nparent = \"" << TomlEscape(parent)
            << "\"\nparentInstanceId = \"" << parentId << "\"\n"
            << "[gameobjects.transform]\nposition = [" << position.x << ", " << position.y << ", " << position.z
            << "]\nrotation = [0.0, 0.0, 0.0, 1.0]\nscale = [1.0, 1.0, 1.0]\n";
    };
    node(rootName, rootId, "", "", {});
    out << "[gameobjects.VFXComponent]\nenabled = true\nplayOnAwake = true\nloop = false\n"
           "speed = 1.0\nduration = 0.0\nautoDestroy = false\n";
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const auto& layer = layers[i];
        node(layer.name, util::GenerateUUID(), rootName, rootId, layer.position);
        out << "[gameobjects.ParticleEmitter]\nversion = " << asset::kParticleEmitterDocumentVersion << "\ncullingEnabled = false\nlodEnabled = false\n"
            << "startDelay = " << layer.startDelay << "\nduration = " << layer.recipe.output.duration
            << "\nlifetime = " << layer.recipe.output.duration << "\nlifetimeRandom = 0.0\n"
            << "loop = false\nemitRate = 0.0\nmaxParticles = 1\nshape = 0\nrandomStartRotation = false\n"
            << "sizeStart = " << layer.size << "\nsizeEnd = " << layer.size << "\nsizeCurvePower = 1.0\n"
            << "emitVelocity = [0.0, 0.0, 0.0]\nvelocitySpread = 0.0\ngravity = [0.0, 0.0, 0.0]\n"
            << "materialPath = \"" << TomlEscape(materialReferences[i]) << "\"\n"
            << "renderMode = 0\nsortMode = 1\nangularVelocityMin = 0.0\nangularVelocityMax = 0.0\n"
            << "colorVariation = 0.0\ncolorStart = [1.0, 1.0, 1.0, 1.0]\ncolorEnd = [1.0, 1.0, 1.0, 0.0]\n"
            << "bursts = [{ time = 0.0, count = 1, cycles = 1, interval = 0.0, probability = 1.0 }]\n";
    }
    out.close();
    const bool written = static_cast<bool>(out);
    if (written) {
        std::filesystem::rename(temporary, file, error);
    }
    if (!written || error) {
        std::error_code cleanup;
        std::filesystem::remove(temporary, cleanup);
        return fail("Cannot finish saving the VFX: " + util::path_util::ToUtf8(file));
    }
    (void)asset::AssetDatabase::GuidFromPath(util::path_util::ToUtf8(file));
    outError.clear();
    return true;
}

bool WriteSingleEmitterVfx(const std::filesystem::path& file, const std::string& rootName,
                           const std::string& materialAssetPath, float lifetime)
{
    const std::string rootId = util::GenerateUUID();
    const std::string emitterId = util::GenerateUUID();
    const float life = (std::max)(lifetime, 0.01f);
    const std::string root = TomlEscape(rootName);
    char numbers[160]{};
    // 周期末では前の粒がまだ生きているため、2 枠で先頭の Burst を欠かさず出す。
    std::snprintf(numbers, sizeof(numbers), "duration = %.4f\nemitRate = 0.0\nlifetime = %.4f\n",
                  life, life);

    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out << "# @note Preview .vfx that plays the baked flipbook as a single layer. Overwritten on every re-bake.\n"
        << "[scene]\nformat_version = 1\n\n"
        << "[prefab]\nformat_version = 1\nroot_count = 1\n\n"
        << "[[gameobjects]]\nname = \"" << root << "\"\ninstanceId = \"" << rootId << "\"\n"
        << "tag = \"Untagged\"\nlayer = 0\nactive = true\nprefabAssetPath = \"\"\nprefabSourceId = \"\"\n"
        << "parent = \"\"\nparentInstanceId = \"\"\n\n"
        << "[gameobjects.transform]\nposition = [0.0, 0.0, 0.0]\nrotation = [0.0, 0.0, 0.0, 1.0]\n"
        << "scale = [1.0, 1.0, 1.0]\n\n"
        << "[gameobjects.VFXComponent]\nenabled = true\nplayOnAwake = true\nloop = true\nspeed = 1.0\n"
        << "duration = 0.0\nautoDestroy = false\n\n"
        << "[[gameobjects]]\nname = \"Flipbook\"\ninstanceId = \"" << emitterId << "\"\n"
        << "tag = \"Untagged\"\nlayer = 0\nactive = true\nprefabAssetPath = \"\"\nprefabSourceId = \"\"\n"
        << "parent = \"" << root << "\"\nparentInstanceId = \"" << rootId << "\"\n\n"
        << "[gameobjects.transform]\nposition = [0.0, 1.0, 0.0]\nrotation = [0.0, 0.0, 0.0, 1.0]\n"
        << "scale = [1.0, 1.0, 1.0]\n\n"
        << "[gameobjects.ParticleEmitter]\nversion = " << asset::kParticleEmitterDocumentVersion << "\ncullingEnabled = false\nlodEnabled = false\n"
        << numbers
        << "loop = true\nmaxParticles = 2\nshape = 0\nrandomStartRotation = false\n"
           "sizeStart = 2.0\nsizeEnd = 2.0\nsizeCurvePower = 1.0\n"
        << "lifetimeRandom = 0.0\nemitVelocity = [0.0, 0.0, 0.0]\nvelocitySpread = 0.0\n"
        << "flowCoupling = 0.0\ngravity = [0.0, 0.0, 0.0]\n"
        << "materialPath = \"" << TomlEscape(materialAssetPath) << "\"\n"
        << "renderMode = 0\nsortMode = 1\nangularVelocityMin = 0.0\nangularVelocityMax = 0.0\n"
        << "colorVariation = 0.0\ncolorStart = [1.0, 1.0, 1.0, 1.0]\ncolorEnd = [1.0, 1.0, 1.0, 1.0]\n"
        << "startDelay = 0.0\n"
        << "bursts = [{ time = 0.0, count = 1, cycles = 1, interval = 0.0, probability = 1.0 }]\n";
    return static_cast<bool>(out);
}

}
