/// @file    ParticleMaterialFactory.cpp
/// @brief   テクスチャ 1 枚から Particle 用 .mat を用意する共有ファクトリ
/// @author  Hasegawa Jin
/// @date    2026-08-22
#include <Editor/VFX/ParticleMaterialFactory.hpp>

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <cctype>

namespace fbzz::editor {
namespace {

/// Particle 用 .mat の置き場。テンプレートが同梱している 25 枚もここにある。
constexpr const char* kParticleMaterialDir = "Assets/Materials/Particles";

/// @brief ブレンドモードをマテリアルファイルに書く名前へ変換する。
/// @param[in] blend パーティクルのブレンドモード。
/// @return Alpha は AlphaBlend、Premultiplied は Premultiplied、それ以外は Additive。
[[nodiscard]] const char* BlendModeName(scene::ParticleBlendMode blend)
{
    switch (blend) {
    case scene::ParticleBlendMode::Alpha:
        return "AlphaBlend";
    case scene::ParticleBlendMode::Premultiplied:
        return "Premultiplied";
    default:
        return "Additive";
    }
}

} // namespace

bool IsTextureAssetPath(const std::string& path)
{
    // 判定もエンジン側の 1 つに寄せる。ここに写しを置くと «Editor は受けるのに
    // エンジンは救わない» 拡張子が生まれる。
    return asset::IsParticleTexturePath(path);
}

std::string EnsureParticleMaterial(const std::string& projectRoot,
                                   const std::string& texturePath,
                                   scene::ParticleBlendMode blend,
                                   std::string* outError)
{
    const auto fail = [outError](const char* message) -> std::string {
        if (outError != nullptr) {
            *outError = message;
        }
        return {};
    };

    if (texturePath.empty()) {
        return fail("No texture is specified");
    }
    if (!IsTextureAssetPath(texturePath)) {
        return fail("Not a texture (.png/.tga/.dds/.jpg)");
    }

    const std::string assetTexture = NormalizeAssetPath(texturePath);
    const std::string textureDisk = ToProjectAssetDiskPath(projectRoot, assetTexture);
    if (!util::file_io::Exists(textureDisk)) {
        return fail("Texture not found");
    }

    // 命名規則はエンジン側 (ParticleMaterialSettings) が正本。ここで組み立て直すと、
    // «作る先» と «ParticlePass が探す先» が食い違って移行が空振りする。
    const std::string assetMaterial =
        asset::ParticleMaterialPathForTexture(assetTexture, blend);
    if (assetMaterial.empty()) {
        return fail("Could not build a material name");
    }
    const std::string materialDisk = ToProjectAssetDiskPath(projectRoot, assetMaterial);

    // 既存ならそのまま使う。上書きすると担当者が手で調整した .mat を壊す。
    if (util::file_io::Exists(materialDisk)) {
        return assetMaterial;
    }

    if (!util::dir_util::EnsureDirectory(
            ToProjectAssetDiskPath(projectRoot, kParticleMaterialDir))) {
        return fail("Cannot create Assets/Materials/Particles");
    }

    // テクスチャ参照は guid で書く。パスで書くと、素材を別フォルダーへ移した瞬間に
    // .mat 側だけが取り残されて「移動しただけで白くなる」ことになる。
    std::string textureRef = assetTexture;
    if (const std::string guid = asset::AssetDatabase::GuidFromPath(textureDisk); !guid.empty()) {
        textureRef = std::string(asset::AssetDatabase::kGuidPrefix) + guid;
    }

    // 見出しは «素材名» だけを出す。パスは下の「素材:」行と重複する。
    const std::string materialName =
        assetMaterial.substr(assetMaterial.find_last_of('/') + 1);

    std::string body;
    body += "# FBZZ Engine\n";
    body += "# " + materialName + "\n";
    body += "# Material auto-generated for Particle.\n";
    body += "# WHY: Placing one material per texture lets multiple Emitters\n";
    body += "#      share the same material settings.\n";
    body += "# An empty shader means 'draw with the built-in Particle.hlsl'.\n";
    body += "# Write shader only when using a procedural shader (requires render_path = \"particle\").\n";
    body += "# Texture: " + assetTexture + "\n";
    body += "version = 1\n";
    body += "shader = \"\"\n";
    body += "blend_mode = \"" + std::string(BlendModeName(blend)) + "\"\n";
    body += "double_sided = true\n";
    body += "depth_write = false\n";
    body += "render_queue = 3000\n";
    body += "render_path = \"particle\"\n";
    body += "mesh_type = \"surface\"\n";
    body += "\n[textures]\n";
    body += "albedo = \"" + textureRef + "\"\n";
    body += "\n[params]\n";
    body += "albedo = [1.0, 1.0, 1.0, 1.0]\n";

    if (!util::file_io::WriteText(materialDisk, body)) {
        return fail("Cannot write the material");
    }

    // 生成直後に .meta を確定させる。索引に載る前に他所から guid 参照されると
    // 「作ったのに壊れた参照」になるため、ここで自己修復を 1 回走らせておく。
    (void)asset::AssetDatabase::GuidFromPath(materialDisk);
    // 実体が生まれる前に一度でも参照されていると、失敗結果がキャッシュへ焼き付いている。
    asset::AssetManager::FlushFailed();

    return assetMaterial;
}

std::shared_ptr<const asset::ParticleMaterialSettings> ResolveParticleMaterialSettings(
    const std::string& materialPath)
{
    if (materialPath.empty()) {
        return nullptr;
    }
    const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(materialPath);
    const auto material = asset::ReadMaterialAuthoring(handle);
    return material ? std::shared_ptr<const asset::ParticleMaterialSettings>(material, &material->Data().particle) : nullptr;
}

bool ParticleMaterialField(const char* label, std::string& materialPath,
                           const std::string& projectRoot,
                           scene::ParticleBlendMode blendForNewMaterial)
{
    // 手入力・ピッカー・D&D のすべてでテクスチャを許す。ここを .mat だけに絞ると
    // 「Asset Browser から .png を掴んでも受け付けない」状態へ戻る。
    constexpr const char* kFilter = ".mat,.png,.tga,.dds,.jpg,.jpeg";
    if (!widgets::AssetPathField(label, materialPath, kFilter, projectRoot)) {
        return false;
    }

    if (!IsTextureAssetPath(materialPath)) {
        return true;
    }

    const std::string texture = materialPath;
    std::string error;
    const std::string material =
        EnsureParticleMaterial(projectRoot, texture, blendForNewMaterial, &error);
    if (material.empty()) {
        // 変換できないテクスチャを materialPath に残すと 1x1 白で描かれ、
        // 「貼ったのに何も出ない」に戻ってしまう。入れる前に捨てる。
        materialPath.clear();
        Toast::Error(LOCT("Could not create the Material: ") + error);
        return true;
    }
    materialPath = material;
    Toast::Success(util::path_util::GetFilename(texture) + " -> "
                   + util::path_util::GetFilename(material));
    return true;
}

} // namespace fbzz::editor
