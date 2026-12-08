/// @file    AssetPreviewTexture.cpp
/// @brief   画像・フォント・Sprite・TextureAsset のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor::assetthumbnail {

/// @brief 画像・フォント・Sprite のサムネイルを描く。画像は ResourceManager が読める原本を読み込み待ちに積み、読み込み済みなら Sprite 設定に応じて描く。
bool PaintTexturePreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    if ((asset::IsPreviewableTextureKind(kind) || kind == asset::AssetKind::Font || target.isSpriteSubAsset) && ctx.resources && ctx.imguiRenderer) {
        const std::string& texturePath = target.isSpriteSubAsset ? target.sourceAssetPath : target.path;
        service.Touch(texturePath);
        TexturePreview& preview = caches.textures[texturePath];
        const auto writeTime = ReadLastWriteTime(texturePath);
        if (writeTime != preview.lastWriteTime) {
            service.ReleaseOwnedTexture(texturePath);
            preview = {};
            preview.lastWriteTime = writeTime;
        }
        if (!preview.handle.IsValid() && !preview.queued && !preview.unsupported && CanAttemptPreview(preview)) {
            service.QueueTextureLoad(preview, texturePath);
        }

        if (preview.handle.IsValid()) {
            void* rawID = ctx.imguiRenderer->GetImTextureID(preview.handle, *ctx.resources);
            if (rawID) {
                if (kind == asset::AssetKind::Font) {
                    DrawSpriteThumbnail(rawID, preview.width, preview.height,
                                        nullptr, "FONT", origin, sz, hovered);
                    return true;
                }
                SpritePreview& spritePreview = caches.sprites[texturePath];
                const std::string metaPath = asset::MetaSidecarPath(texturePath);
                std::filesystem::file_time_type metaWriteTime;
                {
                    FBZZ_PROFILE_SCOPE("AssetBrowser::SpriteMetaStat");
                    metaWriteTime = ReadLastWriteTime(metaPath);
                }
                if (!spritePreview.loaded || spritePreview.lastWriteTime != metaWriteTime) {
                    spritePreview = {};
                    spritePreview.lastWriteTime = metaWriteTime;
                    asset::TextureAsset textureAsset;
                    asset::TexDescSerializer serializer;
                    std::error_code error;
                    const auto bytes = std::filesystem::file_size(util::path_util::FromUtf8(metaPath), error);
                    if (!error && bytes <= 1024 * 1024 && serializer.Load(metaPath, textureAsset)) {
                        spritePreview.settings = std::move(textureAsset.settings);
                    }
                    spritePreview.loaded = true;
                }
                if (IsSpriteTexture(spritePreview.settings.type)) {
                    if (target.isSpriteSubAsset) {
                        const asset::SpriteRect* sprite =
                            target.spriteIndex < spritePreview.settings.sprites.size()
                            ? &spritePreview.settings.sprites[target.spriteIndex]
                            : nullptr;
                        DrawSpriteThumbnail(rawID, preview.width, preview.height,
                                            sprite, nullptr, origin, sz, hovered);
                    } else {
                        const std::string badge = spritePreview.settings.sprites.size() > 1
                            ? "SPRITE x" + std::to_string(spritePreview.settings.sprites.size())
                            : "SPRITE";
                        DrawSpriteThumbnail(rawID, preview.width, preview.height,
                                            nullptr, badge.c_str(), origin, sz, hovered);
                    }
                } else {
                    DrawTextureThumbnail(rawID, preview.width, preview.height, origin, sz, hovered);
                }
                return true;
            }
        }
    }
    return false;
}

/// @brief 画像 + .meta サイドカーの TextureAsset をストリーミングで読み込み、GPU テクスチャを描く。
bool PaintTextureDescriptorPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    // 画像 + .meta sidecar: ImageImporter 経由でロードして GPU テクスチャを表示
    if (kind == asset::AssetKind::TextureDescriptor && ctx.resources && ctx.imguiRenderer) {
        TexDescPreview& preview = caches.textureDescriptors[target.path];
        const auto currentWriteTime = ReadLastWriteTime(target.path);
        if (currentWriteTime != preview.lastWriteTime) {
            if (preview.lease.IsHeld()) {
                asset::AssetStreamer::Engine().Reload(preview.lease.Handle());
            }
            preview.lastWriteTime = currentWriteTime;
            preview.width = preview.height = 0;
            // 中身が変わったので失敗と再試行回数をやり直す
            MarkPreviewSucceeded(preview);
        }
        if (const auto* textureAsset = RequestPreviewAsset(preview.lease, preview, target.path)) {
            preview.handle = preview.lease.Handle();
            if (const auto* texture = ctx.resources->Get(textureAsset->gpuHandle)) {
                preview.width = texture->GetWidth();
                preview.height = texture->GetHeight();
            }
        }
        if (preview.handle.IsValid()) {
            if (const auto* ta = asset::AssetStreamer::Engine().TryGet(preview.lease.Handle())) {
                void* rawID = ctx.imguiRenderer->GetImTextureID(ta->gpuHandle, *ctx.resources);
                if (rawID) {
                    DrawTextureThumbnail(rawID, preview.width, preview.height, origin, sz, hovered);
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
