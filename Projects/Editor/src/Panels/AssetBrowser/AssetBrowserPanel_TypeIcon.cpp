/// @file    AssetBrowserPanel_TypeIcon.cpp
/// @brief   Asset Browser の項目に出す種別アイコン (フォルダー・スクリプト・シーンなど) の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "AssetBrowserCommon.hpp"
#include "../../UI/ContentGlyph.hpp"
#include <Editor/Panels/AssetBrowser/AssetBrowserThumbnail.hpp>
#include <bit>
#include <cstdint>

namespace fbzz::editor {

bool AssetBrowserPanel::DrawOriginalTypeIcon(ImVec2 origin, float size, const Entry& entry, const ImVec4* folderTint)
{
    const auto type = entry.isDir ? assetthumbnail::Icon::FOLDER : assetthumbnail::TypeIcon(asset::ClassifyAssetExtension(entry.ext));
    if (type == assetthumbnail::Icon::NONE) {
        return false;
    }
    void* raw = m_thumbnails.TypeIconTextureId(type, size);
    if (!raw) {
        return false;
    }
    const auto id = static_cast<ImTextureID>(std::bit_cast<std::uintptr_t>(raw));
    ImU32 tint = IM_COL32_WHITE;
    if (entry.isDir) {
        tint = folderTint ? ImGui::ColorConvertFloat4ToU32(*folderTint) : IM_COL32(162, 199, 225, 255);
    }
    ImGui::GetWindowDrawList()->AddImage(id, origin, {origin.x + size, origin.y + size}, {0,0}, {1,1}, tint);
    if (entry.isDir && size >= 2.5f * ImGui::GetFontSize()) {
        const bool dark = folderTint && (0.21f * folderTint->x + 0.72f * folderTint->y + 0.07f * folderTint->z) < 0.45f;
        ui::DrawContentGlyph(ui::FolderGlyph(entry.name), {origin.x + 0.5f * size, origin.y + 0.60f * size},
                             0.26f * size, dark ? IM_COL32(232, 240, 248, 230) : IM_COL32(27, 48, 69, 230));
    }
    return true;
}

} // namespace fbzz::editor
