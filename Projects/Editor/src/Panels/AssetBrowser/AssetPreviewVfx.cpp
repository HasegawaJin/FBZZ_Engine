/// @file    AssetPreviewVfx.cpp
/// @brief   .vfx のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <toml++/toml.hpp>
#include <limits>
#include <Core/Util/FileIO.hpp>

namespace fbzz::editor::assetthumbnail {

/// @brief .vfx の主役エミッターの材質から素材テクスチャ 1 枚を選んで描く。粒子は時間と GPU パスの産物で 1 枚絵にならないため焼かない。
bool PaintVfxPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    // .vfx: 主役エミッターの .mat から素材テクスチャ 1 枚を出す。中身を焼かないのは、
    // 粒子は時間と GPU パスの産物で 1 枚絵にならないため。«何の絵か» だけ出して、
    // 確かめる導線は Inspector の Open in Prefab Mode に預ける。
    if (kind == asset::AssetKind::Vfx && ctx.resources && ctx.imguiRenderer) {
        VfxPreview& preview = caches.vfxs[target.path];
        const auto currentWriteTime = ReadLastWriteTime(target.path);
        if (currentWriteTime != preview.lastWriteTime) {
            preview = {};
            preview.lastWriteTime = currentWriteTime;
        }
        if (!preview.parsed) {
            preview.parsed = true;
            preview.failed = true;
            std::string text;
            if (util::file_io::ReadText(target.path, text)) {
                toml::parse_result result = toml::parse(text);
                if (result) {
                    preview.failed = false;
                    if (auto* gos = result.table()["gameobjects"].as_array()) {
                        // 主役は一番手前に描かれるエミッター。同値なら粒の大きい方。
                        std::string heroMaterial;
                        int   heroPriority = (std::numeric_limits<int>::min)();
                        float heroSize     = -1.0f;
                        for (const auto& item : *gos) {
                            const auto* goTbl = item.as_table();
                            if (!goTbl) {
                                continue;
                            }
                            const auto* emitterTbl = (*goTbl)["ParticleEmitter"].as_table();
                            if (!emitterTbl) {
                                continue;
                            }
                            const std::string matPath =
                                (*emitterTbl)["materialPath"].value_or(std::string{});
                            if (matPath.empty()) {
                                continue;
                            }
                            const int   priority =
                                static_cast<int>((*emitterTbl)["renderPriority"].value_or(int64_t{ 0 }));
                            const float size =
                                static_cast<float>((*emitterTbl)["sizeStart"].value_or(0.0));
                            if (priority > heroPriority ||
                                (priority == heroPriority && size > heroSize)) {
                                heroPriority = priority;
                                heroSize     = size;
                                heroMaterial = matPath;
                            }
                        }
                        if (!heroMaterial.empty()) {
                            // GUID 参照も Assets/ 相対参照も同じ解決規則へ通す。
                            const std::string absMatPath = asset::AssetManager::ResolveAssetPath(heroMaterial);
                            asset::MaterialAssetAuthoring heroAsset;
                            if (asset::LoadMaterialAssetFromFile(absMatPath, heroAsset)) {
                                const std::string texPath = SelectMaterialPreviewTexture(heroAsset);
                                if (!texPath.empty()) {
                                    preview.texturePath = ToTextureLoadPath(texPath, ctx.projectRoot);
                                    preview.hasTexture  = true;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (preview.hasTexture) {
            // 読み込みは通常のテクスチャサムネイルと同じ列に積む (3 件/フレーム)。
            service.Touch(preview.texturePath);
            TexturePreview& texture = caches.textures[preview.texturePath];
            if (!texture.handle.IsValid() && !texture.queued && !texture.unsupported && CanAttemptPreview(texture)) {
                                texture.lastWriteTime = ReadLastWriteTime(preview.texturePath);
service.QueueTextureLoad(texture, preview.texturePath);
            }
            if (texture.handle.IsValid()) {
                if (void* rawID = ctx.imguiRenderer->GetImTextureID(texture.handle, *ctx.resources)) {
                    DrawSpriteThumbnail(rawID, texture.width, texture.height,
                                        nullptr, "VFX", origin, sz, hovered);
                    return true;
                }
            }
        }
        // 素材を引けなければ拡張子アイコンへ落とす (末尾の DrawFileIconAt)。
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
