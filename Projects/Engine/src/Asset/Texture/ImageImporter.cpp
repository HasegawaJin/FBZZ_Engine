/// @file    ImageImporter.cpp
/// @brief   生画像 → TextureAsset。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// 元画像の隣の "<画像>.meta" があれば TexDescSerializer で設定を読み、GPU ロード
/// サイドカーが無ければ GuessTextureType で設定を推定して GPU ロード
#include <Engine/Asset/Texture/ImageImporter.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <cctype>
#include <utility>

namespace fbzz::asset {

std::unique_ptr<TextureAsset> ImageImporter::Import(
    const std::string&         absPath,
    renderer::ResourceManager* resources)
{
    auto asset = std::make_unique<TextureAsset>();

    // 元画像パスを確定する。".meta" を直接渡された場合も元画像へ解決する。
    std::string sourcePath;
    if (!TexDescSerializer::ResolveSourcePath(absPath, sourcePath) || sourcePath.empty()) {
        FBZZ_LOG_WARN("ImageImporter: source resolution failed [%s]", absPath.c_str());
        return nullptr;
    }
    asset->sourcePath = sourcePath;

    // 元画像の隣にある "<画像>.meta" サイドカーがあればインポート設定を読む。
    //       無ければファイル名からタイプを推定してデフォルト設定を適用する。
    const std::string metaPath = MetaSidecarPath(sourcePath);
    bool settingsLoaded = false;
    if (util::file_io::Exists(metaPath)) {
        // guid のみの .meta ([texture] セクションなし) は false が返り、デフォルト設定に落ちる。
        //       破損 TOML の警告は TexDescSerializer 側が出すためここでは扱わない。
        TexDescSerializer ser;
        settingsLoaded = ser.Load(metaPath, *asset);
    }
    if (!settingsLoaded) {
        const TextureType guessed = GuessTextureType(util::path_util::GetFilename(sourcePath));
        asset->settings = DefaultSettingsForType(guessed);
    }

    // GPU テクスチャロード (キャッシュキーは常に元画像パスで安定させる)
    // 固定印を付けない。同期 `Load<TextureAsset>` の固定は AssetStore 側のスロットが持ち、
    //       非同期経路 (AssetStreamer::CompleteNow) が同じ importer で読んだものは後で解放できる。
    if (resources) {
        asset->gpuHandle = resources->Textures().LoadUnpinned(asset->sourcePath,
                                                           asset->settings.flipGreen);
        if (const renderer::ITexture* texture = resources->Get(asset->gpuHandle)) {
            asset->sourceWidth  = texture->GetSourceWidth();
            asset->sourceHeight = texture->GetSourceHeight();
        } else {
            FBZZ_LOG_WARN("ImageImporter: GPU load failed [%s]", asset->sourcePath.c_str());
        }
    }

    return asset;
}

} // namespace fbzz::asset
