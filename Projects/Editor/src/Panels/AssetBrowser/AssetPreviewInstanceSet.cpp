/// @file    AssetPreviewInstanceSet.cpp
/// @brief   InstanceSet のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>

namespace fbzz::editor::assetthumbnail {

/// @brief InstanceSet の最も細かい LOD の部品を 1 枚の RT へ焼いて描く。
bool PaintInstanceSetPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    AssetPreviewCaches& caches = service.Caches();

    if (target.isInstanceSet && ctx.renderer && ctx.resources && ctx.imguiRenderer) {
        auto& preview = caches.instanceSets[target.path];
        const auto writeTime = ReadLastWriteTime(target.path);
        if (preview.lastWriteTime != writeTime) {
            preview.lastWriteTime = writeTime;
            preview.thumbnailRendered = false;
            MarkPreviewSucceeded(preview);
        }
        if (!preview.thumbnailRendered && CanAttemptPreview(preview)) {
            EnsureThumbnailRT(preview, ctx);
            const auto* set = asset::ResolveMeshInstanceDefinition(target.path);
            if (set && !set->Parts().empty() && preview.thumbnailRT.IsValid()) {
                uint32_t lod = set->Parts().front().lod;
                for (const auto& part : set->Parts()) {
                    lod = std::min(lod, part.lod);
                }
                std::vector<std::pair<renderer::Mesh*, const asset::InstanceMeshPart*>> parts;
                for (const auto& part : set->Parts()) {
                    if (part.lod != lod) {
                        continue;
                    }
                    if (auto* mesh = scene::ResolveMeshPath(part.meshPath, *ctx.resources)) {
                        parts.emplace_back(mesh, &part);
                    }
                }
                if (!parts.empty()) {
                    math::Vector3 center{};
                    for (const auto& [mesh, part] : parts) {
                        center += mesh->boundsCenter;
                    }
                    center = center / static_cast<float>(parts.size());
                    float radius = 0.01f;
                    for (const auto& [mesh, part] : parts) {
                        radius = std::max(radius, (mesh->boundsCenter - center).Length() + mesh->boundsRadius);
                    }
                    for (const auto& [mesh, part] : parts) {
                        MaterialPreview material;
                        const auto live = part->materialPath.empty() ? nullptr : asset::ReadMaterialAuthoring(
                            asset::AssetManager::Load<asset::MaterialAsset>(part->materialPath));
                        if (live) {
                            material.asset = live->Data();
                        }
                        const auto flavor = matpreview::DetectFlavor(material.asset);
                        const bool hasMaterial = live && flavor == matpreview::Flavor::Surface
                            && RebuildMaterialThumbnailGpuData(material, ctx);
                        const bool drawn = RenderMeshThumbnail(*ctx.renderer, *ctx.resources, *mesh, preview.thumbnailRT, {},
                            hasMaterial ? SelectMaterialColor(material.asset) : ImVec4{0.67f, 0.73f, 0.65f, 1.0f},
                            hasMaterial ? &material.gpu : nullptr, matpreview::Flavor::Surface,
                            hasMaterial ? &material.asset : nullptr, !preview.thumbnailRendered, center, radius);
                        matpreview::ResetGpuData(material.gpu, ctx.resources);
                        preview.thumbnailRendered = preview.thumbnailRendered || drawn;
                    }
                }
            }
            if (preview.thumbnailRendered) {
                MarkPreviewSucceeded(preview);
            } else {
                MarkPreviewFailed(preview);
            }
        }
        if (DrawThumbnailIfReady(preview, origin, sz, ctx, hovered, "INSTANCE SET")) {
            return true;
        }
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
