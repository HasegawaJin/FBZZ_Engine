/// @file    DependencyViewPanel.cpp
/// @brief   選択アセットへの参照元を一覧表示する依存関係ビューパネル。
/// @author  Hasegawa Jin
/// @date    2026-06-16
#include <Editor/Panels/AssetBrowser/DependencyViewPanel.hpp>
#include "Asset/References/AssetReferenceScan.hpp"
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <imgui.h>
#include <algorithm>

namespace fbzz::editor {

namespace {

/// @brief 1 フレームに進めるファイル数。読み込みは別スレッドなので、画面を止めずにまとめて渡せる。
constexpr std::size_t SCAN_FILES_PER_FRAME = 16;

/// @brief 参照元の種別を示す、2 文字の印。
struct KindBadge {
    const char* text; ///< 印の文字。
    ImVec4 color; ///< 印の色。
};

KindBadge BadgeOf(asset::AssetKind kind)
{
    switch (kind) {
    case asset::AssetKind::Scene:
        return {"SC", {0.3f, 0.6f, 1.0f, 1.0f}};
    case asset::AssetKind::Material:
        return {"MT", {0.5f, 0.9f, 0.4f, 1.0f}};
    case asset::AssetKind::Prefab:
        return {"PF", {0.9f, 0.7f, 0.3f, 1.0f}};
    case asset::AssetKind::AnimatorController:
        return {"AN", {0.8f, 0.4f, 0.9f, 1.0f}};
    case asset::AssetKind::Vfx:
        return {"VX", {0.95f, 0.35f, 0.55f, 1.0f}};
    case asset::AssetKind::Sequence:
        return {"SQ", {0.85f, 0.6f, 0.3f, 1.0f}};
    case asset::AssetKind::BehaviorTree:
        return {"AI", {0.45f, 0.8f, 0.65f, 1.0f}};
    case asset::AssetKind::Terrain:
        return {"TR", {0.35f, 0.7f, 0.3f, 1.0f}};
    case asset::AssetKind::Script:
        return {"C#", {0.6f, 0.75f, 0.95f, 1.0f}};
    default:
        return {"--", {0.5f, 0.5f, 0.5f, 1.0f}};
    }
}

} // namespace

DependencyViewPanel::DependencyViewPanel() : m_scan(std::make_unique<assetrefs::Scan>()) {}

DependencyViewPanel::~DependencyViewPanel() = default;

void DependencyViewPanel::RequestScan(const EditorContext& ctx)
{
    m_scannedPath = ctx.selectedAssetPath;
    m_projectRoot = ctx.projectRoot;
    m_scannedGuid.clear();
    if (m_scannedPath.empty()) {
        return;
    }

    // baked サブアセット (.anim/.mat) は論理パスで選ばれるが、実体は Library/Baked にあり、guid もそちらに索引される。
    const std::string resolved = asset::AssetManager::ResolveAssetPath(m_scannedPath);
    AssetSearch::SetProjectRoot(ctx.projectRoot);
    assetrefs::Request request;
    request.projectRoot = ctx.projectRoot;
    request.targetPath = resolved.empty() ? m_scannedPath : resolved;
    request.searchRevision = AssetSearch::Revision();
    request.databaseRevision = asset::AssetDatabase::Revision();
    request.entries = AssetSearch::Entries();
    request.includeText = true;
    // 参照系なので .meta を新規発行しない。未 Import の FBX には guid が無く、その場合はパス一致だけで探す。
    m_scannedGuid = util::StringUtils::ToLower(asset::AssetDatabase::TryGetGuidFromPath(request.targetPath));
    m_scan->Begin(std::move(request));
}

void DependencyViewPanel::OnRenderContent(EditorContext& ctx)
{
    if (ctx.selectedAssetPath != m_scannedPath || ctx.projectRoot != m_projectRoot) {
        RequestScan(ctx);
    }
    if (m_scannedPath.empty()) {
        widgets::EmptyState(icons::Or(icons::kLink, nullptr),
                            LOCT("No asset selected"),
                            LOCT("Pick an asset in the Asset Browser to see what points at it."));
        return;
    }
    m_scan->Advance(SCAN_FILES_PER_FRAME);
    const auto& report = m_scan->Result();

    const std::string name = util::path_util::GetFilename(m_scannedPath);
    ImGui::TextUnformatted(name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled(LOCT("(%zu ref(s))"), report.owners.size());
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Refresh"))) {
        RequestScan(ctx);
    }

    // guid が無いアセットは「移動したら参照が切れる」状態。黙って劣化させず明示する。
    if (m_scannedGuid.empty()) {
        ImGui::TextColored({ 0.95f, 0.7f, 0.25f, 1.0f },
                           "%s", LOCT("No GUID yet - matched by path only."));
    } else {
        ImGui::TextDisabled("guid: %s", m_scannedGuid.c_str());
    }
    if (!report.finished) {
        ImGui::TextDisabled("%s", LOCT("Scanning saved references..."));
    }

    ImGui::Separator();

    if (report.owners.empty()) {
        if (report.finished) {
            widgets::NoteText(LOCT("No saved asset or script points at this one."));
        }
        return;
    }

    ImGui::BeginChild("##depview_list", { 0.0f, ImGui::GetContentRegionAvail().y }, false);
    for (const auto& owner : report.owners) {
        const KindBadge badge = BadgeOf(asset::ClassifyAssetPath(owner.path));
        const bool byGuid = std::any_of(owner.evidence.begin(), owner.evidence.end(),
            [](const assetrefs::Evidence& evidence) { return evidence.kind == "GUID value"; });
        ImGui::TextColored(badge.color, "%s", badge.text);
        ImGui::SameLine();
        ImGui::PushID(owner.path.c_str());
        if (ImGui::Selectable(util::path_util::GetFilename(owner.path).c_str())) {
            SelectAsset(ctx, owner.path);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\n%s", owner.path.c_str(),
                              byGuid ? LOCT("matched by guid")
                                     : LOCT("matched by path (not GUID-encoded yet)"));
        }
        ImGui::PopID();
        // パス参照は移動・リネームで切れる。一覧の中で見分けられるようにする。
        if (!byGuid) {
            ImGui::SameLine();
            ImGui::TextColored({ 0.95f, 0.7f, 0.25f, 1.0f }, "%s", LOCT("(path)"));
        }
    }
    ImGui::EndChild();
}

} // namespace fbzz::editor
