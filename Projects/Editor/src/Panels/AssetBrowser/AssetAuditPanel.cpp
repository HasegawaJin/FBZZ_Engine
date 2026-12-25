/// @file    AssetAuditPanel.cpp
/// @brief   検査の開始・進み具合・4 つの一覧を描く。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Editor/Panels/AssetBrowser/AssetAuditPanel.hpp>
#include "Asset/Audit/AssetAuditSession.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <string>
#include <vector>

namespace fbzz::editor {
namespace {

using assetaudit::BYTES_PER_MIB;

/// @brief 大きさを、読みやすい単位の文字列にする。
std::string AuditSizeText(std::uint64_t bytes)
{
    char text[32];
    const double value = static_cast<double>(bytes);
    if (bytes >= 1024 * BYTES_PER_MIB) {
        std::snprintf(text, sizeof(text), "%.2f GB", value / (1024.0 * static_cast<double>(BYTES_PER_MIB)));
    } else if (bytes >= BYTES_PER_MIB) {
        std::snprintf(text, sizeof(text), "%.1f MB", value / static_cast<double>(BYTES_PER_MIB));
    } else {
        std::snprintf(text, sizeof(text), "%.1f KB", value / 1024.0);
    }
    return text;
}

/// @brief 数を 3 桁ごとに区切る。三角形数は 7 桁を超えるので、区切らないと桁を読み違える。
std::string AuditCountText(std::uint64_t count)
{
    std::string text = std::to_string(count);
    for (std::size_t position = text.size(); position > 3;) {
        position -= 3;
        text.insert(position, 1, ',');
    }
    return text;
}

const char* AuditStageText(assetaudit::AuditStage stage)
{
    switch (stage) {
    case assetaudit::AuditStage::LISTING:
        return LOCT("Listing files");
    case assetaudit::AuditStage::REFERENCES:
        return LOCT("Reading references");
    case assetaudit::AuditStage::DUPLICATES:
        return LOCT("Comparing files of the same size");
    case assetaudit::AuditStage::TEXTURES:
        return LOCT("Measuring textures");
    case assetaudit::AuditStage::MODELS:
        return LOCT("Counting triangles");
    }
    return "";
}

/// @brief 素材 1 つのセルを描く。クリックすると Asset Browser で見せる。
void DrawAuditAsset(EditorContext& ctx, const std::string& projectRoot, const std::string& path)
{
    ImGui::TableNextColumn();
    if (ImGui::Selectable(path.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) {
        const std::string absolute = projectRoot + '/' + path;
        ctx.requests.Post(request::RevealAsset{ absolute, true });
        SelectAsset(ctx, absolute);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("%s\nClick to show it in the Asset Browser"), path.c_str());
    }
}

/// @brief 数値のセルを、桁をそろえて右寄せで描く。
void DrawAuditNumber(const std::string& text)
{
    ImGui::TableNextColumn();
    const float space = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(text.c_str()).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (std::max)(space, 0.0f));
    ImGui::TextUnformatted(text.c_str());
}

/// @brief 使っている素材かどうかのセルを描く。
void DrawAuditUse(bool used)
{
    ImGui::TableNextColumn();
    if (used) {
        ImGui::TextUnformatted(LOCT("Used"));
    } else {
        ImGui::TextDisabled("%s", LOCT("Unused"));
    }
}

/// @brief 載せるものが無い一覧に、そのことを書く。空の表だけを出すと、壊れているように見える。
/// @param[in] rows 一覧の行数。
/// @return 書いたら true。表は描かない。
bool DrawAuditEmpty(std::size_t rows)
{
    if (rows != 0) {
        return false;
    }
    ImGui::TextDisabled("%s", LOCT("Nothing found."));
    return true;
}

/// @brief 一覧の表を始める。見出しと素材の列は、スクロールしても残る。
/// @param[in] id 表の ID。
/// @param[in] columns 列の数。
/// @param[in] minWidthEm 素材の名前を読める、表の幅の下限 [文字の大きさ]。パネルがこれより細ければ、横にスクロールさせる。
bool BeginAuditTable(const char* id, int columns, float minWidthEm)
{
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter
        | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;
    const float minWidth = ImGui::GetFontSize() * minWidthEm;
    const bool narrow = ImGui::GetContentRegionAvail().x < minWidth;
    if (!ImGui::BeginTable(id, columns, FLAGS | (narrow ? ImGuiTableFlags_ScrollX : ImGuiTableFlags_None),
            ImVec2(0.0f, 0.0f), narrow ? minWidth : 0.0f)) {
        return false;
    }
    ImGui::TableSetupScrollFreeze(1, 1);
    return true;
}

/// @brief 幅を文字の大きさで決めた列を足す。
void AuditColumn(const char* label, float widthEm)
{
    ImGui::TableSetupColumn(label, ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * widthEm);
}

/// @brief 件数付きのタブを描く。ID は件数が変わっても同じ。
bool BeginAuditTab(const char* id, const char* label, std::size_t count)
{
    const std::string text = std::string(label) + " (" + AuditCountText(count) + ")###" + id;
    return ImGui::BeginTabItem(text.c_str());
}

/// @brief 読めなかったファイルなどを、件数の文と、カーソルを合わせると出る一覧で知らせる。
/// @param[in] format 件数を 1 つ受け取る文。
/// @param[in] paths 知らせるファイル。空なら何も描かない。
void DrawAuditNotice(const char* format, const std::vector<std::string>& paths)
{
    if (paths.empty()) {
        return;
    }
    char text[256];
    std::snprintf(text, sizeof(text), format, paths.size());
    // 折り返して複数行になっても、どの行に合わせても一覧が出るようにまとめる。
    ImGui::BeginGroup();
    widgets::NoteText(text, EditorTheme::Color(ThemeColor::Warning));
    ImGui::EndGroup();
    if (!ImGui::IsItemHovered() || !ImGui::BeginTooltip()) {
        return;
    }
    constexpr std::size_t MAX_LINES = 20;
    for (std::size_t index = 0; index < (std::min)(paths.size(), MAX_LINES); ++index) {
        ImGui::TextUnformatted(paths[index].c_str());
    }
    if (paths.size() > MAX_LINES) {
        ImGui::TextUnformatted("...");
    }
    ImGui::EndTooltip();
}

} // namespace

AssetAuditPanel::AssetAuditPanel()
    : m_session(std::make_shared<assetaudit::AssetAuditSession>())
    , m_textureLimitMiB(assetaudit::DEFAULT_TEXTURE_LIMIT_MIB)
    , m_triangleLimit(assetaudit::DEFAULT_TRIANGLE_LIMIT)
{
}

AssetAuditPanel::~AssetAuditPanel() = default;

void AssetAuditPanel::OnUpdate(EditorContext& ctx, float dt)
{
    static_cast<void>(dt);
    // 画面を閉じていても、操作から始めた検査の結果を受け取る。
    m_session->Update(ctx.projectRoot);
}

void AssetAuditPanel::DrawHeader(const EditorContext& ctx)
{
    if (m_session->IsRunning()) {
        if (ImGui::Button(LOC("Stop"))) {
            m_session->Cancel();
            return;
        }
        // 3 つの値は検査の合間に別々に読むので、段階が変わる瞬間に 1 フレームだけ食い違うことがある。表示だけなので困らない。
        const auto& progress = m_session->Progress();
        const std::uint32_t total = progress.total.load(std::memory_order_relaxed);
        const std::uint32_t done = (std::min)(progress.done.load(std::memory_order_relaxed), total);
        const std::string text = std::string(AuditStageText(progress.stage.load(std::memory_order_relaxed)))
            + "  " + AuditCountText(done) + " / " + AuditCountText(total);
        ImGui::SameLine();
        ImGui::ProgressBar(total == 0 ? 0.0f : static_cast<float>(done) / static_cast<float>(total), ImVec2(-FLT_MIN, 0.0f), text.c_str());
        return;
    }

    const auto* report = m_session->Report();
    if (!report) {
        if (widgets::EmptyState(icons::Or(icons::kSearch, nullptr), LOCT("No audit yet"),
                LOCT("Finds unused assets, identical files, heavy textures and models without LOD. No file is changed."),
                ctx.projectRoot.empty() ? nullptr : LOC("Start Audit"))) {
            m_session->Start(ctx.projectRoot);
        }
        return;
    }
    if (ImGui::Button(LOC("Audit Again"))) {
        m_session->Start(ctx.projectRoot);
    }
    ImGui::SameLine();
    ImGui::TextDisabled(LOCT("%zu files checked"), report->coverage.files);
    if (m_session->IsStale()) {
        widgets::NoteText(LOCT("Assets changed after this audit. Audit again to update the lists."), EditorTheme::Color(ThemeColor::Warning));
    }
    DrawAuditNotice(LOCT("%zu file(s) could not be read. Assets used only from them are listed as unused."), report->coverage.unreadable);
}

void AssetAuditPanel::DrawUnused(EditorContext& ctx, const assetaudit::AuditReport& report)
{
    widgets::TextWrapped("%s", LOCT("No scene, script, data file or project setting leads to these assets. Names built while the game runs cannot be found, so check before deleting."));
    if (DrawAuditEmpty(report.unused.size())) {
        return;
    }
    ImGui::TextDisabled(LOCT("Total %s"), AuditSizeText(report.UnusedBytes()).c_str());
    if (!BeginAuditTable("##unused", 3, 42.0f)) {
        return;
    }
    ImGui::TableSetupColumn(LOC("Asset"), ImGuiTableColumnFlags_WidthStretch, 2.0f);
    AuditColumn(LOC("Size"), 6.0f);
    ImGui::TableSetupColumn(LOC("Referenced only by"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableHeadersRow();

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(report.unused.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const auto& entry = report.unused[static_cast<std::size_t>(row)];
            ImGui::TableNextRow();
            DrawAuditAsset(ctx, report.projectRoot, entry.path);
            DrawAuditNumber(AuditSizeText(entry.bytes));
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", entry.referrer.c_str());
        }
    }
    ImGui::EndTable();
}

void AssetAuditPanel::DrawDuplicates(EditorContext& ctx, const assetaudit::AuditReport& report)
{
    widgets::TextWrapped("%s", LOCT("Files with exactly the same content. Point every reference at one of them before deleting the others."));
    if (DrawAuditEmpty(report.duplicates.size())) {
        return;
    }
    ImGui::TextDisabled(LOCT("Total %s"), AuditSizeText(report.WastedBytes()).c_str());
    if (!BeginAuditTable("##duplicates", 4, 40.0f)) {
        return;
    }
    ImGui::TableSetupColumn(LOC("Asset"), ImGuiTableColumnFlags_WidthStretch);
    AuditColumn(LOC("Size"), 6.0f);
    AuditColumn(LOC("Can be freed"), 7.0f);
    AuditColumn(LOC("Usage"), 5.0f);
    ImGui::TableHeadersRow();

    // 見えている行だけを描けるよう、組とファイルを 1 列に並べ直す。
    struct Row {
        std::size_t group; ///< 組の添字。
        std::size_t file; ///< 組の中のファイルの添字。
    };
    std::vector<Row> rows;
    for (std::size_t group = 0; group < report.duplicates.size(); ++group) {
        for (std::size_t file = 0; file < report.duplicates[group].files.size(); ++file) {
            rows.push_back({group, file});
        }
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    while (clipper.Step()) {
        for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
            const Row& row = rows[static_cast<std::size_t>(index)];
            const auto& group = report.duplicates[row.group];
            ImGui::TableNextRow();
            // 縞模様を 1 行おきではなく組ごとに付けて、どこまでが同じ中身かを見せる。
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(row.group % 2 == 0 ? ImGuiCol_TableRowBg : ImGuiCol_TableRowBgAlt));
            DrawAuditAsset(ctx, report.projectRoot, group.files[row.file].path);
            DrawAuditNumber(row.file == 0 ? AuditSizeText(group.bytes) : std::string{});
            DrawAuditNumber(row.file == 0 ? AuditSizeText(group.WastedBytes()) : std::string{});
            DrawAuditUse(group.files[row.file].used);
        }
    }
    ImGui::EndTable();
}

void AssetAuditPanel::DrawTextures(EditorContext& ctx, const assetaudit::AuditReport& report)
{
    widgets::TextWrapped("%s", LOCT("GPU memory with every mip loaded, using the current import settings."));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
    ImGui::InputInt(LOC("GPU memory (at least, MiB)"), &m_textureLimitMiB);
    m_textureLimitMiB = (std::max)(m_textureLimitMiB, 0);
    DrawAuditNotice(LOCT("The size of %zu image(s) could not be read."), report.coverage.unknownTextures);
    const std::size_t count = report.CountTexturesAtLeast(static_cast<std::uint64_t>(m_textureLimitMiB) * BYTES_PER_MIB);
    if (DrawAuditEmpty(count) || !BeginAuditTable("##textures", 6, 58.0f)) {
        return;
    }
    ImGui::TableSetupColumn(LOC("Asset"), ImGuiTableColumnFlags_WidthStretch);
    AuditColumn(LOC("Resolution"), 8.0f);
    AuditColumn(LOC("Pixel format"), 6.0f);
    AuditColumn(LOC("GPU memory"), 7.0f);
    AuditColumn(LOC("With BC7"), 7.0f);
    AuditColumn(LOC("Usage"), 5.0f);
    ImGui::TableHeadersRow();

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(count));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const auto& texture = report.textures[static_cast<std::size_t>(row)];
            ImGui::TableNextRow();
            DrawAuditAsset(ctx, report.projectRoot, texture.path);
            DrawAuditNumber(std::to_string(texture.width) + " x " + std::to_string(texture.height));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(texture.format.c_str());
            DrawAuditNumber(AuditSizeText(texture.gpuBytes));
            DrawAuditNumber(texture.compressedBytes == 0 ? std::string("-") : AuditSizeText(texture.compressedBytes));
            DrawAuditUse(texture.used);
        }
    }
    ImGui::EndTable();
}

void AssetAuditPanel::DrawModels(EditorContext& ctx, const assetaudit::AuditReport& report)
{
    widgets::TextWrapped("%s", LOCT("Placed without an LOD Group and without LODs in the placement data. All triangles are drawn even when the model is far away."));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
    ImGui::InputInt(LOC("Triangles (at least)"), &m_triangleLimit, 1000, 10000);
    m_triangleLimit = (std::max)(m_triangleLimit, 0);
    DrawAuditNotice(LOCT("%zu model(s) are not imported yet, so their triangles are unknown."), report.coverage.unmeasuredModels);
    const auto models = report.ModelsAtLeast(static_cast<std::uint64_t>(m_triangleLimit));
    if (DrawAuditEmpty(models.size()) || !BeginAuditTable("##models", 5, 60.0f)) {
        return;
    }
    ImGui::TableSetupColumn(LOC("Asset"), ImGuiTableColumnFlags_WidthStretch, 2.0f);
    AuditColumn(LOC("Triangles"), 7.0f);
    AuditColumn(LOC("Placed"), 6.0f);
    AuditColumn(LOC("Placed triangles"), 9.0f);
    ImGui::TableSetupColumn(LOC("Placed in"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableHeadersRow();

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(models.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const auto& model = *models[static_cast<std::size_t>(row)];
            ImGui::TableNextRow();
            DrawAuditAsset(ctx, report.projectRoot, model.path);
            DrawAuditNumber(AuditCountText(model.triangles));
            DrawAuditNumber(AuditCountText(model.placements));
            DrawAuditNumber(AuditCountText(model.placedTriangles));
            ImGui::TableNextColumn();
            const std::string more = model.owners.size() > 1 ? " +" + std::to_string(model.owners.size() - 1) : std::string{};
            ImGui::TextDisabled("%s%s", model.owners.empty() ? "" : model.owners.front().c_str(), more.c_str());
        }
    }
    ImGui::EndTable();
}

void AssetAuditPanel::OnRenderContent(EditorContext& ctx)
{
    DrawHeader(ctx);
    const auto* report = m_session->Report();
    if (!report || !ImGui::BeginTabBar("##lists")) {
        return;
    }
    if (BeginAuditTab("unused", LOCT("Unused"), report->unused.size())) {
        DrawUnused(ctx, *report);
        ImGui::EndTabItem();
    }
    if (BeginAuditTab("duplicates", LOCT("Duplicates"), report->duplicates.size())) {
        DrawDuplicates(ctx, *report);
        ImGui::EndTabItem();
    }
    const auto textureLimit = static_cast<std::uint64_t>(m_textureLimitMiB) * BYTES_PER_MIB;
    if (BeginAuditTab("textures", LOCT("Heavy textures"), report->CountTexturesAtLeast(textureLimit))) {
        DrawTextures(ctx, *report);
        ImGui::EndTabItem();
    }
    if (BeginAuditTab("models", LOCT("No LOD"), report->ModelsAtLeast(static_cast<std::uint64_t>(m_triangleLimit)).size())) {
        DrawModels(ctx, *report);
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

} // namespace fbzz::editor
