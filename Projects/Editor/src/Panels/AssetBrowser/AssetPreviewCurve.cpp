/// @file    AssetPreviewCurve.cpp
/// @brief   .curve / .gradient のサムネイル描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetPreviewPaint.hpp"
#include <Editor/Panels/Preview/CurveAssetPreview.hpp>

namespace fbzz::editor::assetthumbnail {

/// @brief .curve / .gradient の読み込み済みデータを縮小表示する。
bool PaintCurvePreview(AssetThumbnailService& service, [[maybe_unused]] EditorContext& ctx, const PreviewTarget& target, const PreviewArea& area)
{
    const ImVec2 origin = area.origin;
    const float sz = area.size;
    const bool hovered = area.hovered;
    const asset::AssetKind kind = target.kind;
    AssetPreviewCaches& caches = service.Caches();

    if (kind == asset::AssetKind::Curve || kind == asset::AssetKind::Gradient) {
        CurveAssetPreview& preview = caches.curves[target.path];
        const auto writeTime = ReadLastWriteTime(target.path);
        if (writeTime != preview.lastWriteTime) {
            preview = {};
            preview.lastWriteTime = writeTime;
        }
        if (!preview.parsed) {
            preview.parsed = true;
            preview.valid = asset::LoadParticleCurveAssetFile(target.path, preview.asset);
        }
        const bool hasPayload = preview.valid &&
            (kind == asset::AssetKind::Curve ? preview.asset.hasCurve : preview.asset.hasGradient);
        if (hasPayload) {
            DrawThumbnailFrame(origin, sz, hovered);
            const ImVec2 previewOrigin{ origin.x + 6.0f, origin.y + 6.0f };
            const ImVec2 previewSize{ std::max(1.0f, sz - 12.0f),
                                      std::max(1.0f, sz - 25.0f) };
            ImDrawList* draw = ImGui::GetWindowDrawList();
            if (kind == asset::AssetKind::Curve) {
                curvepreview::DrawCurve(draw, preview.asset.curve, previewOrigin, previewSize);
            } else {
                curvepreview::DrawGradient(draw, preview.asset.gradient, previewOrigin, previewSize);
            }
            DrawThumbnailLabel(draw, origin, sz, kind == asset::AssetKind::Curve ? "CURVE" : "GRAD");
            return true;
        }
    }
    return false;
}

} // namespace fbzz::editor::assetthumbnail
