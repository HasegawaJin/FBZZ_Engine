/// @file    AssetPreviewMaterial.cpp
/// @brief   .mat のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor::assetthumbnail {

/// @brief .mat のサムネイルを描く。球に焼ける材質は RT へ焼き、焼けない材質は代表テクスチャまたは色見本を出す。
bool PaintMaterialPreview(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    if (kind == asset::AssetKind::Material) {
        MaterialPreview& preview = caches.materials[target.path];
        const auto currentWriteTime = ReadLastWriteTime(target.path);
        // 3 つ目の条件は「取り込み直後にまだ書き終わっていなかった .mat」の救済。
        // 更新時刻はコピー完了時点で確定してしまうため、mtime 監視だけでは拾えない。
        if (!preview.loaded || currentWriteTime != preview.lastWriteTime ||
            (preview.failed && CanAttemptPreview(preview))) {
            preview.asset = {};
            if (asset::LoadMaterialAssetFromFile(target.path, preview.asset)) {
                MarkPreviewSucceeded(preview);
            } else {
                MarkPreviewFailed(preview);
            }
            preview.loaded = true;
            preview.lastWriteTime = currentWriteTime;
            ResetMaterialPreviewGpuState(preview, service.Resources());
        }

        // Inspector で編集中の .mat は、保存を待たずにサムネイルへ反映する。
        // ファイル更新時刻だけだとスライダーを動かしている最中の見た目が古いままになるので、
        // Inspector が値変更のたびに進めるリビジョンを見る。
        if (!ctx.materialPreviewRevisions.empty()) {
            const std::string relPath = NormalizeAssetPath(target.path);
            const uint64_t revision = ctx.MaterialPreviewRevision(relPath);
            if (revision != 0 && revision != preview.liveRevision) {
                preview.liveRevision = revision;
                if (const auto live = asset::ReadMaterialAuthoring(asset::AssetManager::Load<asset::MaterialAsset>(relPath))) {
                    preview.asset = live->Data();
                    MarkPreviewSucceeded(preview);
                    preview.loaded = true;
                    // ここでは GPU リソースを捨てず、再描画フラグを落とすだけ。ドラッグ中は
                    // 毎フレーム通るので、定数バッファを作り直すと生成/破棄が延々と続く。
                    preview.thumbnailRendered = false;
                }
            }
        }

        // シェーダーファイルが変更された場合もサムネイルをリセットする
        if (preview.loaded && !preview.failed && !preview.asset.shaderPath.empty()) {
            const std::string resolvedShader = preview.asset.shaderPath.empty()
                ? "Assets/Shaders/Material/Surface/Fallback.hlsl"
                : preview.asset.shaderPath;
            const auto shaderWriteTime = ReadLastWriteTime(
                util::path_util::NormalizePathSeparators(ctx.projectRoot + "/" + resolvedShader));
            if (shaderWriteTime != preview.shaderLastWriteTime && shaderWriteTime != std::filesystem::file_time_type{}) {
                preview.shaderLastWriteTime = shaderWriteTime;
                ResetMaterialPreviewGpuState(preview, service.Resources());
            }
        }

        if (!preview.failed && ctx.renderer && ctx.resources && ctx.imguiRenderer) {
            const std::string previewTexturePath = SelectMaterialPreviewTexture(preview.asset);
            if (previewTexturePath != preview.previewTexturePath) {
                preview.previewTexturePath = previewTexturePath;
                preview.previewTexture = {};
                preview.previewTextureWidth = 0;
                preview.previewTextureHeight = 0;
                preview.thumbnailRendered = false;
            }

            TexturePreview* representative = nullptr;
            if (!previewTexturePath.empty()) {
                const std::string dependencyPath = ToTextureLoadPath(previewTexturePath, ctx.projectRoot);
                service.Touch(dependencyPath);
                auto& texture = caches.textures[dependencyPath];
                const auto writeTime = ReadLastWriteTime(dependencyPath);
                if (writeTime != texture.lastWriteTime) {
                    service.ReleaseOwnedTexture(dependencyPath);
                    texture = {};
                    texture.lastWriteTime = writeTime;
                }
                if (!texture.handle.IsValid() && !texture.queued && !texture.unsupported && CanAttemptPreview(texture)) {
                    service.QueueTextureLoad(texture, dependencyPath);
                }
                representative = &texture;
                preview.previewTexture = texture.handle;
                preview.previewTextureWidth = texture.width;
                preview.previewTextureHeight = texture.height;
            }

            // 球に焼けない .mat はここで畳む。RT も確保しない (使わないまま 1 枚寝かせる)。
            // 素材があればその絵、無ければ色見本。«何も出ない» で終わらせない。
            const matpreview::Flavor flavor = matpreview::DetectFlavor(preview.asset);
            if (flavor == matpreview::Flavor::Unsupported) {
                const char* badge = MaterialThumbnailBadge(preview.asset);
                if (preview.previewTexture.IsValid()) {
                    if (void* rawID = ctx.imguiRenderer->GetImTextureID(preview.previewTexture, *ctx.resources)) {
                        DrawSpriteThumbnail(rawID, preview.previewTextureWidth, preview.previewTextureHeight,
                                            nullptr, badge, origin, sz, hovered);
                        return true;
                    }
                }
                DrawMaterialSwatchThumbnail(preview.asset, badge, origin, sz, hovered);
                const auto state = representative && representative->queued ? assetthumbnail::State::PENDING
                    : representative && representative->failed ? assetthumbnail::State::FAILED
                    : assetthumbnail::State::UNSUPPORTED;
                DrawPreviewStateBadge(origin, sz, target.name, state);
                return true;
            }

            EnsureThumbnailRT(preview, ctx);
            if (!preview.thumbnailRendered && preview.thumbnailRT.IsValid()) {
                // 形状は MaterialPreviewCore が Flavor に合わせて選ぶ
                // (Surface / Skinned は球、Terrain / Water は細分割した平面、
                // UI は ortho の矩形なのでメッシュを持たない、草の Fiber は平面)。
                renderer::Mesh* previewMesh = matpreview::ShapeMesh(
                    *ctx.resources, matpreview::ThumbnailShape(preview.asset, flavor), flavor);
                const bool meshReady = previewMesh || matpreview::UsesOwnGeometry(flavor);

                if (meshReady && RebuildMaterialThumbnailGpuData(preview, ctx)) {
                    matpreview::RenderDesc desc;
                    desc.target   = preview.thumbnailRT;
                    desc.mesh     = previewMesh;
                    desc.flavor   = flavor;
                    desc.material = std::make_shared<const asset::MaterialAssetAuthoring>(preview.asset);
                    desc.gpu      = &preview.gpu;
                    desc.fiberMode = matpreview::DefaultFiberMode(preview.asset);
                    preview.thumbnailRendered =
                        matpreview::Render(*ctx.renderer, *ctx.resources, desc);
                }
            }
            if (DrawThumbnailIfReady(preview, origin, sz, ctx, hovered, "MAT")) {
                return true;
            }
            // 球へは焼けるはずなのに焼けなかった .mat (シェーダーが壊れている・
            // ShaderDescriptor が引けない等) も、色だけは出して拡張子アイコンに落とさない。
            DrawMaterialSwatchThumbnail(preview.asset, "MAT", origin, sz, hovered);
            if (preview.failed) {
                DrawPreviewStateBadge(origin, sz, target.name, assetthumbnail::State::FAILED);
            }
            return true;
        }
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
