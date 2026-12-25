/// @file    AssetBrowserPanel_References.cpp
/// @brief   参照元の保存根拠・更新範囲・不明な来歴を表示する。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#include "AssetBrowserCommon.hpp"
#include "Asset/References/AssetReferenceScan.hpp"
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <memory>
#include <string>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor {
namespace {

void DrawImportMetadata(const assetrefs::ImportMetadata& metadata)
{
    if (!metadata.sourceDcc.empty()) {
        ImGui::TextDisabled(LOCT("Recorded import setting: model.source_dcc = %s"), metadata.sourceDcc.c_str());
    }
    if (!metadata.importer.empty()) {
        ImGui::TextDisabled(LOCT("Recorded importer: %s"), metadata.importer.c_str());
    }
    if (metadata.importerVersion >= 0) {
        ImGui::TextDisabled(LOCT("Recorded importer version: %lld"), static_cast<long long>(metadata.importerVersion));
    }
    if (metadata.unreadable) {
        ImGui::TextDisabled("%s", LOCT("Import metadata unavailable: missing access, changed, malformed or over 64 KiB."));
    }
}

} // namespace

void AssetBrowserPanel::StartFindReferences(EditorContext& ctx, const std::string& path)
{
    AssetSearch::SetProjectRoot(ctx.projectRoot);
    m_findRefs.targetPath = path;
    if (!m_findRefs.scan) {
        m_findRefs.scan = std::make_shared<assetrefs::Scan>();
    }
    m_findRefs.scan->Begin({ctx.projectRoot, path, AssetSearch::Revision(),
        asset::AssetDatabase::Revision(), AssetSearch::Entries()});
}

void AssetBrowserPanel::DrawFindRefsPopup(EditorContext& ctx)
{
    // エントリの ID・表示方式・clipper に依存させず、パネルで一度だけ描く。
    if (m_findRefs.open) {
        ImGui::OpenPopup("##find_refs");
        m_findRefs.open = false;
    }
    ImGui::SetNextWindowSize({720.0f, 620.0f}, ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("##find_refs", nullptr, ImGuiWindowFlags_NoTitleBar)) {
        return;
    }

    ImGui::TextUnformatted(LOCT("Find References - saved reference evidence"));
    widgets::TextWrapped("%s", m_findRefs.targetPath.c_str());
    ImGui::Separator();
    if (!m_findRefs.scan) {
        ImGui::TextDisabled("%s", LOCT("No reference snapshot."));
    } else if (!util::path_util::SamePathText(ctx.projectRoot, m_findRefs.scan->Result().projectRoot)) {
        widgets::TextWrapped("%s", LOCT("The project changed. Close this window and request references for the current project."));
    } else {
        if (ImGui::Button(LOC("Refresh saved references"))) {
            StartFindReferences(ctx, m_findRefs.targetPath);
        }
        m_findRefs.scan->Advance();
        const auto& report = m_findRefs.scan->Result();
        const bool sameIndex = m_findRefs.scan->MatchesSnapshot(ctx.projectRoot,
            AssetSearch::Revision(), asset::AssetDatabase::Revision());
        ImGui::SameLine();
        ImGui::TextDisabled("%s %zu / %zu", report.finished ? LOCT("Snapshot complete:") : LOCT("Reading:"),
            report.processed, report.candidates);
        ImGui::TextDisabled(LOCT("Snapshot %llu | search generation %llu | GUID generation %llu"),
            static_cast<unsigned long long>(report.generation),
            static_cast<unsigned long long>(report.searchRevision),
            static_cast<unsigned long long>(report.databaseRevision));
        if (!sameIndex) {
            widgets::TextWrapped("%s", LOCT("The asset/GUID index changed. This snapshot is stale; refresh to capture it again."));
        }
        widgets::TextWrapped("%s", LOCT("On-demand saved-file snapshot. Content edits can occur without an index change; refresh after saving."));
        ImGui::TextDisabled("%s", LOCT("Added source / provenance: Unknown (not recorded by existing metadata)."));
        ImGui::TextDisabled("%s", LOCT("Verification / sample / production role: Unknown (not recorded)."));
        DrawImportMetadata(report.metadata);
        widgets::TextWrapped("%s", LOCT("Import settings describe how an asset was imported; they do not establish who added it or its purpose."));
        ImGui::Separator();
        widgets::TextWrapped("%s", LOCT("Exact values saved in the project's Assets: scenes, prefabs, materials, animation, effects, terrain, placement data, data assets, image-based lighting and bitmap fonts."));
        widgets::TextWrapped("%s", LOCT("Scripts/dynamic loading, binary/other formats, sidecar contents, external/shared owners, generated dependencies, transitive use and unsaved scenes are outside this scan. A serialized value alone does not prove runtime use."));
        ImGui::TextDisabled(LOCT("Parsed %zu | unsupported indexed files %zu | unreadable/changed %zu | over limit %zu | malformed %zu"),
            report.parsed, report.unsupported, report.unreadable, report.oversized, report.malformed);
        if (report.limited) {
            widgets::TextWrapped("%s", LOCT("Partial result: a limit on files, file size, nesting or evidence was reached."));
        }
        if (report.unresolvedHints) {
            widgets::TextWrapped("%s", LOCT("Unresolved GUID hints are unverified candidates, shown separately from GUID/path matches."));
        }
        widgets::TextWrapped("%s", LOCT("No detected reference does not establish safe deletion."));
        ImGui::Separator();
        ImGui::TextDisabled(LOCT("%zu owner file(s) with serialized evidence%s"), report.owners.size(),
            report.finished ? "" : LOCT(" (partial while reading)"));
        ImGui::BeginChild("##refs_list", {0.0f, (std::max)(80.0f, ImGui::GetContentRegionAvail().y - 38.0f)}, true);
        if (report.owners.empty()) {
            ImGui::TextDisabled("%s", report.finished ? LOCT("No references detected in the scanned scope.") : LOCT("No references detected so far."));
        }
        for (const auto& owner : report.owners) {
            ImGui::PushID(owner.path.c_str());
            const auto relative = util::path_util::FromUtf8(owner.path).lexically_relative(
                util::path_util::FromUtf8(report.projectRoot));
            const std::string label = relative.empty() ? owner.path : util::path_util::ToUtf8(relative);
            ImGui::TextDisabled("%s", owner.kind.c_str());
            if (ImGui::Selectable(label.c_str())) {
                // 既存 reveal 経路でフォルダ移動・選択・ping を行い、scene 自体は開かない。
                ctx.requests.Post(request::RevealAsset{ owner.path, true });
                SelectAsset(ctx, owner.path);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("Show owner in Asset Browser\n%s"), owner.path.c_str());
            }
            for (const auto& evidence : owner.evidence) {
                widgets::TextWrapped(LOCT("  %s | line %u | %s"), evidence.kind.c_str(), evidence.line, evidence.field.c_str());
            }
            ImGui::TextDisabled("%s", LOCT("  Added source: Unknown | Verification role: Unknown"));
            DrawImportMetadata(owner.metadata);
            ImGui::Separator();
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    if (ImGui::Button(LOC("Close"))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

} // namespace fbzz::editor
