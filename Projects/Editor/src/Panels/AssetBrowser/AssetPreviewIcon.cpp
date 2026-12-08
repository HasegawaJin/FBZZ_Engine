/// @file    AssetPreviewIcon.cpp
/// @brief   Asset Browser のアイコン 1 個ぶんのサムネイルを、アセット種別ごとの Paint 関数へ振り分ける。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <Editor/Asset/Browser/AssetKindPreview.hpp>
#include <filesystem>
#include <system_error>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor::assetthumbnail {

namespace {

/// @brief アセット種別に合う Paint 関数を呼ぶ。
/// @param[in,out] service サムネイルのキャッシュと資源の持ち主。
/// @param[in,out] ctx     Editor の文脈。
/// @param[in]     target  描く項目。
/// @param[in]     area    描く矩形と状態。
/// @return サムネイルを描けたら true。描けなかった (読み込み中・失敗・非対応) なら false で、呼び出し側が拡張子アイコンへ落とす。
bool PaintByKind(AssetThumbnailService& service, EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    // InstanceSet は拡張子ではなく中身で決まるため、種別より先に見る。
    if (target.isInstanceSet) {
        return PaintInstanceSetPreview(service, ctx, target, area);
    }
    // Sprite の切り抜きは元の画像の拡張子を持つが、画像とは別の行として描く。
    if (target.isSpriteSubAsset) {
        return PaintTexturePreview(service, ctx, target, area);
    }
    switch (target.kind) {
    case asset::AssetKind::Texture:
    case asset::AssetKind::CompressedTexture:
    case asset::AssetKind::Icon:
    case asset::AssetKind::Font:
        return PaintTexturePreview(service, ctx, target, area);
    case asset::AssetKind::TextureDescriptor:
        return PaintTextureDescriptorPreview(service, ctx, target, area);
    case asset::AssetKind::Material:
        return PaintMaterialPreview(service, ctx, target, area);
    case asset::AssetKind::Model:
        return PaintModelPreview(service, ctx, target, area);
    case asset::AssetKind::Mesh:
        if (PaintMeshSubAssetPreview(service, ctx, target, area)) {
            return true;
        }
        return PaintMeshPreview(service, ctx, target, area);
    case asset::AssetKind::Prefab:
        return PaintPrefabPreview(service, ctx, target, area);
    case asset::AssetKind::Vfx:
        return PaintVfxPreview(service, ctx, target, area);
    case asset::AssetKind::Terrain:
        return PaintTerrainPreview(service, ctx, target, area);
    case asset::AssetKind::Curve:
    case asset::AssetKind::Gradient:
        return PaintCurvePreview(service, ctx, target, area);
    default:
        return false;
    }
}

} // namespace

PreviewPaintResult PaintAssetPreviewIcon(AssetThumbnailService& service, EditorContext& ctx,
                                         const PreviewTarget& target, const PreviewArea& area)
{
    AssetPreviewCaches& caches = service.Caches();
    PreviewPaintResult result;
    service.Touch(target.path);

    // 種別はこの関数の全分岐で共通に使う。
    const asset::AssetKind kind = target.kind;
    const bool previewType = asset::IsPreviewableTextureKind(kind) || kind == asset::AssetKind::Font ||
        asset::IsMeshLikeKind(kind) || target.isSpriteSubAsset || kind == asset::AssetKind::TextureDescriptor ||
        assetpreview::IsTextPreviewKind(kind) || target.isInstanceSet;
    const bool textPreview = assetpreview::IsTextPreviewKind(kind) || target.isInstanceSet;

    // 本文を読んで解析する種別は、大きすぎるファイルを読まずに諦める。
    if (textPreview) {
        std::error_code error;
        const auto bytes = std::filesystem::file_size(util::path_util::FromUtf8(target.path), error);
        if (error || bytes > 1024 * 1024) {
            result.showBadge = true;
            result.badge = error ? State::FAILED : State::UNSUPPORTED;
            return result;
        }
    }

    // Cold 3D thumbnail work is limited to one visible entry per ImGui frame across this panel.
    if (asset::IsMeshLikeKind(kind) || kind == asset::AssetKind::Material || kind == asset::AssetKind::Prefab ||
        kind == asset::AssetKind::Terrain || target.isInstanceSet) {
        auto needsWork = [&](const auto& cache) {
            const auto it = cache.find(target.path);
            if (it == cache.end()) {
                return true;
            }
            const auto& item = it->second;
            if constexpr (requires { item.thumbnailRendered; }) {
                if (item.thumbnailRendered || item.unsupported || !CanAttemptPreview(item)) {
                    return false;
                }
                if constexpr (requires { item.lease; }) {
                    if (item.lease.IsHeld() && !asset::AssetStreamer::Engine().TryGet(item.lease.Handle())) {
                        return false;
                    }
                }
                if constexpr (requires { item.parsed; item.hasMesh; }) {
                    if (item.parsed && !item.hasMesh) {
                        return false;
                    }
                }
                if constexpr (requires { item.asset; item.loaded; }) {
                    if (item.loaded && matpreview::DetectFlavor(item.asset) == matpreview::Flavor::Unsupported) {
                        return false;
                    }
                }
                return true;
            } else {
                return !item.mat.thumbnailRendered && (!item.parsed || item.hasMaterial) && CanAttemptPreview(item.mat);
            }
        };
        const bool work = kind == asset::AssetKind::Model || target.isSubAsset ? needsWork(caches.models)
            : asset::IsMeshLikeKind(kind) ? needsWork(caches.meshes)
            : kind == asset::AssetKind::Material ? needsWork(caches.materials)
            : kind == asset::AssetKind::Prefab ? needsWork(caches.prefabs)
            : target.isInstanceSet ? needsWork(caches.instanceSets) : needsWork(caches.terrains);
        if (work) {
            const int frame = ImGui::GetFrameCount();
            if (!service.TryBeginColdWork(frame)) {
                result.showBadge = true;
                result.badge = State::PENDING;
                return result;
            }
        }
    }

    if (PaintByKind(service, ctx, target, area)) {
        result.drawn = true;
        return result;
    }

    // どの Paint 関数も描けなかった。拡張子アイコンへ落とし、プレビューを持つ種別には状態バッジを添える。
    if (previewType) {
        auto state = State::UNSUPPORTED;
        auto read = [&](const auto& cache, const std::string& key) {
            const auto it = cache.find(key);
            if (it == cache.end()) {
                return;
            }
            if constexpr (requires { it->second.failed; }) {
                const auto& preview = it->second;
                if constexpr (requires { preview.unsupported; }) {
                    if (preview.unsupported) {
                        state = State::UNSUPPORTED;
                        return;
                    }
                }
                state = preview.failed ? State::FAILED : State::PENDING;
                if constexpr (requires { preview.pending; }) {
                    if (preview.pending) {
                        state = State::PENDING;
                    }
                }
                if constexpr (requires { preview.parsed; preview.hasMesh; }) {
                    if (preview.parsed && !preview.hasMesh) {
                        state = State::UNSUPPORTED;
                    }
                }
            }
        };
        read(caches.textures, target.isSpriteSubAsset ? target.sourceAssetPath : target.path);
        read(caches.materials, target.path);
        read(caches.meshes, target.path);
        read(caches.instanceSets, target.path);
        read(caches.models, target.path);
        read(caches.prefabs, target.path);
        read(caches.textureDescriptors, target.path);
        if (kind == asset::AssetKind::Vfx) {
            const auto it = caches.vfxs.find(target.path);
            if (it != caches.vfxs.end()) {
                if (it->second.failed) {
                    state = State::FAILED;
                } else if (it->second.hasTexture) {
                    read(caches.textures, it->second.texturePath);
                }
            }
        }
        if (kind == asset::AssetKind::Curve || kind == asset::AssetKind::Gradient) {
            state = State::FAILED;
        }
        result.showBadge = true;
        result.badge = state;
    }
    return result;
}

} // namespace fbzz::editor::assetthumbnail
