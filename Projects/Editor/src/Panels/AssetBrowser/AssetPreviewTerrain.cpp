/// @file    AssetPreviewTerrain.cpp
/// @brief   .terrain のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <toml++/toml.hpp>
#include <Core/Util/FileIO.hpp>

namespace fbzz::editor::assetthumbnail {

/// @brief .terrain を解析し、最初に .mat を持つ層で描く。材質が無いときは丘のシルエットを描く。
bool PaintTerrainPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    // .terrain: 最初に .mat を持つ層の diffuse でサムネイル、なければ丘アイコン
    if (kind == asset::AssetKind::Terrain) {
        if (ctx.renderer && ctx.resources && ctx.imguiRenderer) {
            TerrainPreview& preview = caches.terrains[target.path];
            const auto currentWriteTime = ReadLastWriteTime(target.path);
            if (currentWriteTime != preview.lastWriteTime) {
                if (service.Resources() && preview.mat.thumbnailRT.IsValid()) {
                    service.Resources()->Release(preview.mat.thumbnailRT);
                }
                matpreview::ResetGpuData(preview.mat.gpu, service.Resources());
                preview = {};
                preview.lastWriteTime = currentWriteTime;
            }
            if (!preview.parsed) {
                preview.parsed = true;
                std::string text;
                if (util::file_io::ReadText(target.path, text)) {
                    toml::parse_result result = toml::parse(text);
                    if (result) {
                        const toml::table* terrainTbl = result.table()["terrain"].as_table();
                        if (!terrainTbl) {
                            terrainTbl = &result.table();
                        }
                        std::string matPath;
                        // 層数は可変で、先頭の層が空 (既定の白) のこともある。最初に .mat を持つ層で描く。
                        if (const auto* layerArr = (*terrainTbl)["layerMaterials"].as_array()) {
                            for (const toml::node& layerNode : *layerArr) {
                                matPath = layerNode.value_or(std::string{});
                                if (!matPath.empty()) {
                                    break;
                                }
                            }
                        }
                        if (!matPath.empty()) {
                            std::string absMatPath = matPath;
                            if (absMatPath.starts_with("Assets/") && !ctx.projectRoot.empty()) {
                                absMatPath = ctx.projectRoot + "/" + absMatPath;
                            }
                            preview.hasMaterial = asset::LoadMaterialAssetFromFile(absMatPath, preview.mat.asset);
                            preview.mat.loaded = true;
                            preview.mat.lastWriteTime = ReadLastWriteTime(absMatPath);
                        }
                    }
                }
            }
            if (preview.hasMaterial && CanAttemptPreview(preview.mat)) {
                EnsureThumbnailRT(preview.mat, ctx);
                if (!preview.mat.thumbnailRendered) {
                    renderer::Mesh* terrainMesh = matpreview::ShapeMesh(
                        *ctx.resources, matpreview::Shape::Plane, matpreview::Flavor::Terrain);
                    if (terrainMesh && RebuildMaterialThumbnailGpuData(preview.mat, ctx)) {
                        preview.mat.thumbnailRendered = RenderMeshThumbnail(
                            *ctx.renderer, *ctx.resources,
                            *terrainMesh,
                            preview.mat.thumbnailRT,
                            preview.mat.previewTexture,
                            SelectMaterialColor(preview.mat.asset),
                            &preview.mat.gpu,
                            matpreview::Flavor::Terrain,
                            &preview.mat.asset);
                        if (preview.mat.thumbnailRendered) {
                            MarkPreviewSucceeded(preview.mat);
                        } else {
                            MarkPreviewFailed(preview.mat);
                        }
                    }
                }
                if (DrawThumbnailIfReady(preview.mat, origin, sz, ctx, hovered, "TERRAIN")) {
                    return true;
                }
            }
        }
        // フォールバック: 丘シルエットアイコン
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImU32 sky  = IM_COL32( 60, 100,  60, 255);
            const ImU32 land = IM_COL32( 80, 160,  70, 255);
            const ImU32 brd  = IM_COL32(140, 210, 120, 255);
            dl->AddRectFilled({ origin.x, origin.y }, { origin.x + sz, origin.y + sz }, sky, sz * 0.08f);
            dl->AddRect      ({ origin.x, origin.y }, { origin.x + sz, origin.y + sz }, brd, sz * 0.08f, 0, 1.0f);
            const float base = origin.y + sz * 0.95f;
            const float h    = sz * 0.40f;
            ImVec2 terrain[8] = {
                { origin.x,           base          },
                { origin.x + sz*0.0f, base          },
                { origin.x + sz*0.2f, base - h*0.5f },
                { origin.x + sz*0.4f, base - h      },
                { origin.x + sz*0.6f, base - h*0.6f },
                { origin.x + sz*0.8f, base - h*0.8f },
                { origin.x + sz,      base - h*0.3f },
                { origin.x + sz,      base          },
            };
            dl->AddConvexPolyFilled(terrain, 8, land);
            DrawThumbnailLabel(dl, origin, sz, "TERRAIN");
            return true;
        }
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
