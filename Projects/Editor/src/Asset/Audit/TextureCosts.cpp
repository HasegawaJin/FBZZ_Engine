/// @file    TextureCosts.cpp
/// @brief   画像のヘッダーと取り込み設定から、読み込んだ後の量を見積もる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "TextureCosts.hpp"
#include "AssetUsage.hpp"
#include "AuditInventory.hpp"
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/Textures/TextureMemoryEstimate.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>

namespace fbzz::editor::assetaudit {
namespace {

/// @brief 画像の取り込み設定を返す。.meta に設定が無ければ、読み込み側と同じ推定に従う。
asset::TextureImportSettings TextureSettingsOf(const std::string& path)
{
    asset::TextureImportSettings settings = asset::DefaultSettingsForType(
        asset::GuessTextureType(util::path_util::GetFilename(path)));
    static_cast<void>(asset::GetCachedTextureImportSettings(path, settings));
    return settings;
}

bool IsMeasuredTexture(const AuditFile& file)
{
    return file.packaged && (file.kind == asset::AssetKind::Texture || file.kind == asset::AssetKind::CompressedTexture);
}

} // namespace

std::vector<TextureCost> MeasureTextures(const AuditInventory& inventory, const AssetUsage& usage,
    AuditProgress& progress, const std::stop_token& stop, AuditCoverage& coverage)
{
    const auto& files = inventory.Files();
    progress.Begin(AuditStage::TEXTURES,
        static_cast<std::size_t>(std::count_if(files.begin(), files.end(), IsMeasuredTexture)));

    std::vector<TextureCost> textures;
    for (std::size_t index = 0; index < files.size() && !stop.stop_requested(); ++index) {
        if (!IsMeasuredTexture(files[index])) {
            continue;
        }
        progress.Step();
        const std::string path = inventory.AbsolutePath(index);
        renderer::TextureFileShape shape;
        if (!renderer::ReadTextureFileShape(path, shape)) {
            coverage.unknownTextures.push_back(files[index].path);
            continue;
        }

        asset::TextureImportSettings settings = TextureSettingsOf(path);
        const auto current = renderer::EstimateTextureMemory(shape, asset::ToTextureMipSettings(settings, path));
        // 圧縮を選んだ場合の量は、設定だけを変えて同じ計算に通す。選べない画像では今と同じ量になる。
        settings.compression = asset::TextureCompression::BC7;
        const auto compressed = renderer::EstimateTextureMemory(shape, asset::ToTextureMipSettings(settings, path));

        TextureCost cost;
        cost.path = files[index].path;
        cost.width = current.extent.width;
        cost.height = current.extent.height;
        cost.format = current.format;
        cost.gpuBytes = current.bytes;
        cost.compressedBytes = compressed.bytes < current.bytes ? compressed.bytes : 0;
        cost.used = usage.used[index];
        textures.push_back(std::move(cost));
    }
    std::stable_sort(textures.begin(), textures.end(),
        [](const TextureCost& left, const TextureCost& right) { return left.gpuBytes > right.gpuBytes; });
    return textures;
}

} // namespace fbzz::editor::assetaudit
