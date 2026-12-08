/// @file    AssetPreviewPrefab.cpp
/// @brief   .prefab のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <toml++/toml.hpp>
#include <Core/Util/FileIO.hpp>

namespace fbzz::editor::assetthumbnail {

/// @brief .prefab を解析し、メッシュを持つ場合に 3D サムネイルを描く。メッシュが無ければ描かない。
bool PaintPrefabPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    // .prefab: TOML を解析してメッシュを持つ場合は 3D サムネイル、なければキューブアイコン
    if (kind == asset::AssetKind::Prefab) {
        if (ctx.renderer && ctx.resources && ctx.imguiRenderer) {
            PrefabPreview& preview = caches.prefabs[target.path];
            const auto currentWriteTime = ReadLastWriteTime(target.path);
            if (currentWriteTime != preview.lastWriteTime) {
                if (service.Resources() && preview.thumbnailRT.IsValid()) {
                    service.Resources()->Release(preview.thumbnailRT);
                }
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
                            for (const auto& item : *gos) {
                                const auto* goTbl = item.as_table();
                                if (!goTbl) {
                                    continue;
                                }
                                // SkinnedMeshRenderer を優先 (フルモデルパス)
                                if (auto* smrTbl = (*goTbl)["SkinnedMeshRenderer"].as_table()) {
                                    const std::string mp = (*smrTbl)["modelPath"].value_or(std::string{});
                                    if (!mp.empty()) {
                                        preview.meshPath = mp;
                                        preview.hasMesh = true;
                                        break;
                                    }
                                }
                                if (auto* mrTbl = (*goTbl)["MeshRenderer"].as_table()) {
                                    const std::string mp = (*mrTbl)["mesh"].value_or(std::string{});
                                    if (!mp.empty()) {
                                        preview.meshPath = mp;
                                        preview.hasMesh = true;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (preview.hasMesh && CanAttemptPreview(preview)) {
                EnsureThumbnailRT(preview, ctx);
                {
                    std::string absPath = preview.meshPath;
                    if (absPath.starts_with("Assets/") && !ctx.projectRoot.empty()) {
                        absPath = ctx.projectRoot + "/" + absPath;
                    }
                    preview.model = RequestPreviewAsset(preview.lease, preview, absPath);
                }
                if (preview.model && !preview.thumbnailRendered && preview.thumbnailRT.IsValid()) {
                    if (preview.model && !preview.model->meshes.empty() && preview.model->meshes.front()) {
                        preview.thumbnailRendered = RenderMeshThumbnail(
                            *ctx.renderer, *ctx.resources,
                            *preview.model->meshes.front(),
                            preview.thumbnailRT,
                            renderer::ResourceHandle<renderer::TextureTag>{},
                            { 0.35f, 0.82f, 0.95f, 1.0f });
                    }
                    if (preview.thumbnailRendered) {
                        MarkPreviewSucceeded(preview);
                    } else {
                        MarkPreviewFailed(preview);
                    }
                }
                if (DrawThumbnailIfReady(preview, origin, sz, ctx, hovered, "PREFAB")) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
