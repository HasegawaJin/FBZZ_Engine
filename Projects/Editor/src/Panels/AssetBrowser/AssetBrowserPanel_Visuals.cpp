/// @file    AssetBrowserPanel_Visuals.cpp
/// @brief   アセット種別アイコン、プレビューの状態表示とキャッシュの寿命管理。
/// @author  Hasegawa Jin
/// @date    2026-10-11
#include "AssetBrowserCommon.hpp"
#include "../../UI/ContentGlyph.hpp"
#include <Editor/Panels/AssetBrowser/AssetBrowserThumbnail.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <string>

namespace fbzz::editor {

void AssetBrowserPanel::TouchAssetPreview(const std::string& path)
{
    if (!m_previewAccess.contains(path) && m_previewAccess.size() >= assetthumbnail::MAX_CACHE_ENTRIES) {
        const auto oldest = std::min_element(m_previewAccess.begin(), m_previewAccess.end(),
            [](const auto& left, const auto& right) { return left.second < right.second; });
        const std::string key = oldest->first;
        ResetSingleAssetPreviewCache(key);
    }
    m_previewAccess[path] = ++m_previewAccessSerial;
}

void AssetBrowserPanel::ResetAssetPreviewCache(const std::string& path)
{
    std::vector<std::string> affected;
    const std::string normalized = util::FileSystem::NormalizePathSeparators(path);
    for (const auto& [key, serial] : m_previewAccess) {
        const std::string candidate = util::FileSystem::NormalizePathSeparators(key);
        if (util::FileSystem::SamePathText(candidate, normalized) ||
            util::FileSystem::IsChildPathText(candidate, normalized) || candidate.starts_with(normalized + "::")) {
            affected.push_back(key);
        }
    }
    for (const auto& key : affected) {
        ResetSingleAssetPreviewCache(key);
    }
    ResetSingleAssetPreviewCache(path);
    // Cached Prefab/VFX/Terrain images depend on other assets; re-evaluate on dependency changes.
    auto releaseDependent = [&](auto& cache) {
        std::vector<std::string> keys;
        for (const auto& item : cache) {
            keys.push_back(item.first);
        }
        for (const auto& key : keys) {
            ResetSingleAssetPreviewCache(key);
        }
    };
    releaseDependent(m_prefabPreviews);
    releaseDependent(m_instanceSetPreviews);
    releaseDependent(m_vfxPreviews);
    releaseDependent(m_terrainPreviews);
}

bool AssetBrowserPanel::DrawOriginalTypeIcon(ImVec2 origin, float size, const Entry& entry, const ImVec4* folderTint)
{
    const auto type = entry.isDir ? assetthumbnail::Icon::FOLDER : assetthumbnail::TypeIcon(asset::ClassifyAssetExtension(entry.ext));
    if (type == assetthumbnail::Icon::NONE || !m_resources || !m_thumbnailGui) {
        return false;
    }
    const auto& sizes = assetthumbnail::ICON_SIZES;
    const float pixels = size * std::max(1.0f, ImGui::GetIO().DisplayFramebufferScale.x);
    size_t scaleIndex = 0;
    while (scaleIndex + 1 < sizes.size() && sizes[scaleIndex] < pixels) {
        ++scaleIndex;
    }
    const size_t index = static_cast<size_t>(type) * sizes.size() + scaleIndex;
    auto& handle = m_typeIcons[index];
    if (!m_typeIconAttempted[index]) {
        m_typeIconAttempted[index] = true;
        const std::string name = std::string(assetthumbnail::IconName(type)) + std::to_string(sizes[scaleIndex]) + ".png";
        const auto root = util::FileSystem::PathFromUtf8(m_typeIconRoot);
        auto source = util::FileSystem::PathFromUtf8(__FILE__);
        for (int parent = 0; parent < 6; ++parent) {
            source = source.parent_path();
        }
        const std::array<std::filesystem::path, 3> roots{
            root / "share/fbzz/Assets/Icons/AssetBrowser", root / "Assets/Icons/AssetBrowser",
            source / "Assets/Icons/AssetBrowser"
        };
        for (const auto& candidate : roots) {
            std::error_code error;
            if (!std::filesystem::is_regular_file(candidate / name, error)) {
                continue;
            }
            const auto image = assetthumbnail::Decode(candidate / name);
            if (image.state == assetthumbnail::State::READY) {
                handle = m_resources->Textures().Create(image.rgba.data(), image.width, image.height);
            }
            if (handle.IsValid()) {
                break;
            }
        }
    }
    if (!handle.IsValid()) {
        return false;
    }
    void* raw = m_thumbnailGui->GetImTextureID(handle, *m_resources);
    if (!raw) {
        return false;
    }
    const auto id = static_cast<ImTextureID>(std::bit_cast<std::uintptr_t>(raw));
    ImU32 tint = IM_COL32_WHITE;
    if (entry.isDir) tint = folderTint ? ImGui::ColorConvertFloat4ToU32(*folderTint) : IM_COL32(162, 199, 225, 255);
    ImGui::GetWindowDrawList()->AddImage(id, origin, {origin.x + size, origin.y + size}, {0,0}, {1,1}, tint);
    if (entry.isDir && size >= 2.5f * ImGui::GetFontSize()) {
        const bool dark = folderTint && (0.21f * folderTint->x + 0.72f * folderTint->y + 0.07f * folderTint->z) < 0.45f;
        ui::DrawContentGlyph(ui::FolderGlyph(entry.name), {origin.x + 0.5f * size, origin.y + 0.60f * size},
                             0.26f * size, dark ? IM_COL32(232, 240, 248, 230) : IM_COL32(27, 48, 69, 230));
    }
    return true;
}

void AssetBrowserPanel::DrawAssetPreviewState(ImVec2 origin, float size, const Entry& entry,
                                             assetthumbnail::State state)
{
    if (state == assetthumbnail::State::READY) {
        return;
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float radius = std::clamp(size * 0.13f, 3.0f, 9.0f);
    const ImVec2 center{ origin.x + size - radius - 1, origin.y + size - radius - 1 };
    draw->AddCircleFilled(center, radius + 1, IM_COL32(20, 23, 28, 240));
    const ImU32 color = state == assetthumbnail::State::FAILED ? IM_COL32(255, 174, 154, 255)
        : state == assetthumbnail::State::PENDING ? IM_COL32(182, 223, 235, 255) : IM_COL32(200, 205, 215, 255);
    draw->AddCircle(center, radius, color, 16, 1.5f);
    if (state == assetthumbnail::State::PENDING) {
        draw->AddLine(center, { center.x, center.y - radius * 0.55f }, color, 1.5f);
        draw->AddLine(center, { center.x + radius * 0.5f, center.y }, color, 1.5f);
    } else if (state == assetthumbnail::State::FAILED) {
        draw->AddLine({ center.x, center.y - radius * 0.5f }, { center.x, center.y + radius * 0.1f }, color, 1.5f);
        draw->AddCircleFilled({ center.x, center.y + radius * 0.5f }, 1, color);
    } else {
        draw->AddLine({ center.x - radius * 0.45f, center.y + radius * 0.45f },
                      { center.x + radius * 0.45f, center.y - radius * 0.45f }, color, 1.5f);
    }
    if (ImGui::IsMouseHoveringRect(origin, { origin.x + size, origin.y + size })) {
        const char* message = state == assetthumbnail::State::PENDING ? "Preview loading"
            : state == assetthumbnail::State::FAILED ? "Preview failed; changes or Refresh allow retry"
            : "Preview unavailable for this content or size; asset-type icon shown";
        ImGui::SetTooltip("%s\n%s", entry.name.c_str(), message);
    }
}

void AssetBrowserPanel::CreateResources(renderer::ResourceManager&)
{
    // サムネイルと種別アイコンは表示のたびに作る。リセット後も DrainTexLoadQueue と各描画が作り直す。
}

void AssetBrowserPanel::ReleaseResources(renderer::ResourceManager& resources)
{
    // 返却先は引数の Manager。呼び出し中だけ m_resources をそれに向ける。
    renderer::ResourceManager* const previous = m_resources;
    m_resources = &resources;
    ClearAllAssetPreviews();
    for (auto handle : m_typeIcons) {
        if (handle.IsValid()) {
            resources.Release(handle);
        }
    }
    m_typeIcons = {};
    m_typeIconAttempted = {};
    m_resources = previous;
}

void AssetBrowserPanel::OnShutdown()
{
    m_resourceBinding.Unbind();
    ClearAllAssetPreviews();
    if (m_resources) for (auto handle : m_typeIcons) if (handle.IsValid()) m_resources->Release(handle);
    m_typeIcons = {};
    m_typeIconAttempted = {};
    m_thumbnailGui = nullptr;
    m_resources = nullptr;
}

} // namespace fbzz::editor
