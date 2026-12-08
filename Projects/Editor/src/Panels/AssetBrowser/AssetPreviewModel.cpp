/// @file    AssetPreviewModel.cpp
/// @brief   モデル原本・仮想 .mesh サブアセット・.mesh のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <limits>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor::assetthumbnail {

namespace {

/// @brief FBX の従属アセットを Library/Baked/`<guid>` から解決する。
/// @note インポーターが生成する .fzasset / .mat の正規配置を一箇所に固定し、
/// @note AssetBrowser がモデル原本 隣の中間生成物へ依存しないようにする。
std::filesystem::path ResolveModelGeneratedDir(const std::string& sourcePath, const char* generatedName)
{
    const std::string bakedDir = asset::AssetManager::BakedDirForSource(sourcePath);
    if (bakedDir.empty()) {
        return {};
    }
    return util::path_util::FromUtf8(bakedDir) / generatedName;
}

} // namespace

/// @brief インポート済みモデル原本の LOD0 全サブメッシュとパッケージマテリアルを 1 枚の RT へ焼いて描く。
bool PaintModelPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    // インポート済み .fbx: LOD0 サブメッシュ + パッケージマテリアルを 3D プレビュー。
    // FBX を第一級アセットとして扱い、内部 .fzasset コンテナを UI へ露出しない。
    std::string previewModelPath;
    if (kind == asset::AssetKind::Model) {
        previewModelPath = target.path;
    }
    if (!previewModelPath.empty() && ctx.renderer && ctx.resources && ctx.imguiRenderer) {
        ModelAssetPreview& preview = caches.models[previewModelPath];
        std::string previewWritePath = previewModelPath;
        if (kind == asset::AssetKind::Model) {
            const std::filesystem::path p = util::path_util::FromUtf8(target.path);
            const std::string stem = util::path_util::ToUtf8(p.stem());
            const std::string fbxGuid = asset::AssetDatabase::TryGetGuidFromPath(
                util::path_util::NormalizePathSeparators(target.path));
            if (!fbxGuid.empty()) {
                const std::filesystem::path bakedPath =
                    util::path_util::FromUtf8(ctx.projectRoot)
                    / "Library" / "Baked" / fbxGuid / (stem + asset::FZASSET_EXTENSION);
                const std::string resolved = util::path_util::NormalizePathSeparators(
                    util::path_util::ToUtf8(bakedPath));
                if (util::file_io::Exists(resolved)) {
                    previewWritePath = resolved;
                }
            }
        }
        // 物理実体は Library/Baked の内部コンテナなので、更新検知は解決後のパスで行う。
        const auto currentWriteTime = ReadLastWriteTime(previewWritePath);
        if (currentWriteTime != preview.lastWriteTime) {
            if (service.Resources())
                for (auto& slot : preview.slotMaterials) {
                    matpreview::ResetGpuData(slot.gpu, service.Resources());
                }
            preview.slotMaterials.clear();
            preview.materialsLoaded = false;
            preview.lastWriteTime = currentWriteTime;
            if (preview.lease.IsHeld()) {
                asset::AssetStreamer::Engine().Reload(preview.lease.Handle());
            }
            preview.thumbnailRendered = false;
            MarkPreviewSucceeded(preview);
        }
        EnsureThumbnailRT(preview, ctx);
        RequestPreviewAsset(preview.lease, preview, previewModelPath);
        preview.handle = preview.lease.Handle();
        // マテリアルスロットを初回ロード (materials/slotName.mat -> per-slot MaterialPreview)
        if (asset::AssetStreamer::Engine().TryGet(preview.lease.Handle()) && !preview.materialsLoaded) {
            preview.materialsLoaded = true;
            const std::string matDir = util::path_util::NormalizePathSeparators(
                util::path_util::ToUtf8(
                    ResolveModelGeneratedDir(previewModelPath, "materials")));
            if (const asset::ModelAsset* m0 = asset::AssetStreamer::Engine().TryGet(preview.lease.Handle())) {
                preview.slotMaterials.resize(m0->materialSlotNames.size());
                for (size_t si = 0; si < m0->materialSlotNames.size(); ++si) {
                    MaterialPreview& mp = preview.slotMaterials[si];
                    const std::string matPath = matDir + "/" + m0->materialSlotNames[si] + ".mat";
                    mp.failed = !asset::LoadMaterialAssetFromFile(matPath, mp.asset);
                    mp.loaded = true;
                }
            }
        }
        if (!preview.pending && !preview.unsupported && !preview.thumbnailRendered && preview.thumbnailRT.IsValid() && CanAttemptPreview(preview)) {
            const asset::ModelAsset* m = asset::AssetStreamer::Engine().TryGet(preview.lease.Handle());
            if (m && !m->lods.empty() && !m->lods[0].submeshes.empty()) {
                // 全サブメッシュの AABB から共通カメラを計算 (Unity 同様すべてのメッシュが写る)
                constexpr float kInf = std::numeric_limits<float>::max();
                math::Vector3 bMin = { kInf,  kInf,  kInf  };
                math::Vector3 bMax = { -kInf, -kInf, -kInf };
                for (const auto& sub : m->lods[0].submeshes) {
                    if (!sub.mesh) {
                        continue;
                    }
                    const math::Vector3 c = sub.mesh->boundsCenter;
                    const float r = sub.mesh->boundsRadius;
                    bMin.x = std::min(bMin.x, c.x - r);
                    bMax.x = std::max(bMax.x, c.x + r);
                    bMin.y = std::min(bMin.y, c.y - r);
                    bMax.y = std::max(bMax.y, c.y + r);
                    bMin.z = std::min(bMin.z, c.z - r);
                    bMax.z = std::max(bMax.z, c.z + r);
                }
                const math::Vector3 combinedCenter = {
                    (bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f, (bMin.z + bMax.z) * 0.5f };
                const float combinedRadius = std::max({ bMax.x - bMin.x,
                                                        bMax.y - bMin.y,
                                                        bMax.z - bMin.z }) * 0.5f;

                bool firstDraw = true;
                for (const auto& sub : m->lods[0].submeshes) {
                    if (!sub.mesh) {
                        continue;
                    }
                    auto* mesh = sub.mesh.get();
                    // resources 未初期化時にロードされた場合 GPU バッファが未作成。CPU データから lazily 作成。
                    if (!mesh->vertexBuffer.IsValid()) {
                        if (!mesh->cpuVertices.empty())
                            mesh->vertexBuffer = ctx.resources->Buffers().CreateVertex(
                                mesh->cpuVertices.data(),
                                mesh->cpuVertices.size() * sizeof(renderer::Vertex),
                                sizeof(renderer::Vertex));
                        else if (!mesh->cpuSkinnedVertices.empty())
                            mesh->vertexBuffer = ctx.resources->Buffers().CreateVertex(
                                mesh->cpuSkinnedVertices.data(),
                                mesh->cpuSkinnedVertices.size() * sizeof(renderer::SkinnedVertex),
                                sizeof(renderer::SkinnedVertex));
                    }
                    if (!mesh->indexBuffer.IsValid() && !mesh->cpuIndices.empty())
                        mesh->indexBuffer = ctx.resources->Buffers().CreateIndex(
                            mesh->cpuIndices.data(), static_cast<uint32_t>(mesh->cpuIndices.size()));

                    MaterialPreview* matPrev = nullptr;
                    if (sub.materialSlotIndex < preview.slotMaterials.size() &&
                        !preview.slotMaterials[sub.materialSlotIndex].failed) {
                        matPrev = &preview.slotMaterials[sub.materialSlotIndex];
                        const matpreview::Flavor slotFlavor = matpreview::DetectFlavor(matPrev->asset);
                        // メッシュ本体の形へ焼くので、板 / 矩形前提の Flavor は材質ごと落とす。
                        if (slotFlavor != matpreview::Flavor::Surface &&
                            slotFlavor != matpreview::Flavor::Skinned) {
                            matPrev = nullptr;
                        } else if (!RebuildMaterialThumbnailGpuData(*matPrev, ctx)) {
                            matPrev = nullptr;
                        }
                    }
                    const bool ok = RenderMeshThumbnail(
                        *ctx.renderer, *ctx.resources,
                        *mesh, preview.thumbnailRT,
                        renderer::ResourceHandle<renderer::TextureTag>{},
                        matPrev ? SelectMaterialColor(matPrev->asset) : ImVec4{ 0.74f, 0.78f, 0.84f, 1.0f },
                        matPrev ? &matPrev->gpu : nullptr,
                        matPrev ? matpreview::DetectFlavor(matPrev->asset) : matpreview::Flavor::Surface,
                        matPrev ? &matPrev->asset : nullptr,
                        firstDraw, combinedCenter, combinedRadius);
                    if (ok) {
                        preview.thumbnailRendered = true;
                        firstDraw = false;
                    }
                }
            }
            if (preview.thumbnailRendered) {
                MarkPreviewSucceeded(preview);
            } else {
                MarkPreviewFailed(preview);
            }
        }
        if (DrawThumbnailIfReady(preview, origin, sz, ctx, hovered, "FBX")) {
            return true;
        }
    }
    return false;
}

/// @brief 仮想 .mesh サブアセット (::mesh:: 合成パス) の、モデルアセット内の特定サブメッシュを描く。
bool PaintMeshSubAssetPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    // 仮想 .mesh サブアセット (::mesh:: 合成パス): .fzasset 内の特定サブメッシュを 3D プレビュー
    {
        const auto mark = target.path.find("::mesh::");
        if (kind == asset::AssetKind::Mesh && target.isSubAsset && mark != std::string::npos &&
            ctx.renderer && ctx.resources && ctx.imguiRenderer) {
            const std::string parentPath = target.path.substr(0, mark);
            const auto submeshIdx = static_cast<size_t>(std::stoi(target.path.substr(mark + 8)));

            ModelAssetPreview& preview = caches.models[target.path];
            const auto parentWriteTime = ReadLastWriteTime(parentPath);
            if (parentWriteTime != preview.lastWriteTime) {
                preview.lastWriteTime    = parentWriteTime;
                if (preview.lease.IsHeld()) {
                    asset::AssetStreamer::Engine().Reload(preview.lease.Handle());
                }
                preview.thumbnailRendered = false;
                MarkPreviewSucceeded(preview);
            }
            EnsureThumbnailRT(preview, ctx);
            RequestPreviewAsset(preview.lease, preview, parentPath);
            preview.handle = preview.lease.Handle();
            if (!preview.pending && !preview.unsupported && !preview.thumbnailRendered && preview.thumbnailRT.IsValid() && CanAttemptPreview(preview)) {
                const asset::ModelAsset* m = asset::AssetStreamer::Engine().TryGet(preview.lease.Handle());
                if (m && !m->lods.empty() && submeshIdx < m->lods[0].submeshes.size() &&
                    m->lods[0].submeshes[submeshIdx].mesh) {
                    auto* mesh = m->lods[0].submeshes[submeshIdx].mesh.get();
                    if (!mesh->vertexBuffer.IsValid()) {
                        if (!mesh->cpuVertices.empty())
                            mesh->vertexBuffer = ctx.resources->Buffers().CreateVertex(
                                mesh->cpuVertices.data(),
                                mesh->cpuVertices.size() * sizeof(renderer::Vertex),
                                sizeof(renderer::Vertex));
                        else if (!mesh->cpuSkinnedVertices.empty())
                            mesh->vertexBuffer = ctx.resources->Buffers().CreateVertex(
                                mesh->cpuSkinnedVertices.data(),
                                mesh->cpuSkinnedVertices.size() * sizeof(renderer::SkinnedVertex),
                                sizeof(renderer::SkinnedVertex));
                    }
                    if (!mesh->indexBuffer.IsValid() && !mesh->cpuIndices.empty())
                        mesh->indexBuffer = ctx.resources->Buffers().CreateIndex(
                            mesh->cpuIndices.data(), static_cast<uint32_t>(mesh->cpuIndices.size()));
                    preview.thumbnailRendered = RenderMeshThumbnail(
                        *ctx.renderer, *ctx.resources,
                        *mesh, preview.thumbnailRT,
                        renderer::ResourceHandle<renderer::TextureTag>{},
                        { 0.74f, 0.78f, 0.84f, 1.0f });
                }
                if (preview.thumbnailRendered) {
                    MarkPreviewSucceeded(preview);
                } else {
                    MarkPreviewFailed(preview);
                }
            }
            if (DrawThumbnailIfReady(preview, origin, sz, ctx, hovered, "MESH")) {
                return true;
            }
        }
    }
    return false;
}

/// @brief 焼き込み済み .mesh の先頭メッシュを RT へ焼いて描く。
bool PaintMeshPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    if (asset::IsMeshLikeKind(kind) && kind != asset::AssetKind::Model && target.path.find("::mesh::") == std::string::npos && ctx.renderer && ctx.resources && ctx.imguiRenderer) {
        MeshPreview& preview = caches.meshes[target.path];
        const auto currentWriteTime = ReadLastWriteTime(target.path);
        if (currentWriteTime != preview.lastWriteTime) {
            preview.lastWriteTime = currentWriteTime;
            preview.model = nullptr;
            if (preview.lease.IsHeld()) {
                asset::AssetStreamer::Engine().Reload(preview.lease.Handle());
            }
            preview.thumbnailRendered = false;
            MarkPreviewSucceeded(preview);
        }
        EnsureThumbnailRT(preview, ctx);
        const bool meshRetryAllowed = CanAttemptPreview(preview);
        preview.model = RequestPreviewAsset(preview.lease, preview, target.path);
        if (preview.model && !preview.thumbnailRendered && meshRetryAllowed && preview.thumbnailRT.IsValid()) {
            if (preview.model && !preview.model->meshes.empty() && preview.model->meshes.front()) {
                preview.thumbnailRendered = RenderMeshThumbnail(
                    *ctx.renderer,
                    *ctx.resources,
                    *preview.model->meshes.front(),
                    preview.thumbnailRT,
                    renderer::ResourceHandle<renderer::TextureTag>{},
                    { 0.74f, 0.78f, 0.84f, 1.0f });
            }
            if (preview.thumbnailRendered) {
                MarkPreviewSucceeded(preview);
            } else {
                MarkPreviewFailed(preview);
            }
        }
        const char* badge = (kind == asset::AssetKind::GenericAsset) ? "ASSET" : "MESH";
        if (DrawThumbnailIfReady(preview, origin, sz, ctx, hovered, badge)) {
            return true;
        }
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
