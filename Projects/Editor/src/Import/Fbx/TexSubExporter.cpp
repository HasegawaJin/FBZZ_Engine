/// @file    TexSubExporter.cpp
/// @brief   textures/ フォルダ内の生画像に "<画像>.meta" サイドカーを自動生成する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// MatSubExporter の後に実行されることを前提とする。
/// GuessTextureType で型を推定し、flipGreen (法線マップ) を設定する。
#include <Editor/Import/Fbx/TexSubExporter.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace fbzz::editor {

namespace {

bool IsImageExtension(const std::string& ext)
{
    static constexpr const char* kExts[] = {
        ".png", ".jpg", ".jpeg", ".tga", ".dds", ".bmp", ".hdr", ".exr"
    };
    for (const auto* e : kExts)
        if (ext == e) {
            return true;
        }
    return false;
}

std::string LowerExt(const std::string& path)
{
    std::string ext = util::path_util::GetExtension(path);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext;
}

} // namespace

bool TexSubExporter::Export(FbxImportContext& ctx)
{
    using namespace asset;
    namespace fs = std::filesystem;

    // .meta 自動生成無効
    if (!ctx.generateTexDescriptors) {
        return true;
    }

    const fs::path texDir = util::path_util::FromUtf8(ctx.manifestDir) / "textures";
    // テクスチャなし
    if (!util::file_io::Exists(texDir)) {
        return true;
    }

    // OpenGL 法線マップ → G を反転する
    const bool flipGreenForNormal =
        (ctx.normalMapConvention == NormalMapConvention::OpenGL);

    for (const auto& entry : fs::directory_iterator(texDir)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string absPath = util::path_util::ToUtf8(entry.path());
        const std::string ext = LowerExt(absPath);
        if (!IsImageExtension(ext)) {
            continue;
        }

        // "Foo.png" -> "Foo.png.meta" のように末尾へ付加する
        // (replace_extension は末尾拡張子を置換してしまうため)。
        const std::string metaPath = asset::MetaSidecarPath(absPath);
        // 既存はスキップ
        if (util::file_io::Exists(metaPath)) {
            continue;
        }

        const std::string filename = util::path_util::GetFilename(absPath);
        const TextureType type = GuessTextureType(filename);
        TextureImportSettings settings = DefaultSettingsForType(type);

        // 法線マップのみ flipGreen を適用
        if (flipGreenForNormal && GetTextureTypeTraits(type).normalMap) {
            settings.flipGreen = true;
        }

        // defaultCompression が Auto でなければ全テクスチャに一括適用
        if (ctx.defaultCompression != TextureCompression::Auto) {
            settings.compression = ctx.defaultCompression;
        }

        // サイドカーは元画像から一意に導出できるため source パスは保持しない。
        TextureAsset asset;
        asset.settings = settings;

        TexDescSerializer ser;
        if (!ser.Save(asset, metaPath)) {
            return false;
        }
    }

    return true;
}

} // namespace fbzz::editor
