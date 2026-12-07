/// @file    AssetBrowserPanel.cpp
/// @brief   AssetBrowserPanel のフォルダツリーとアセットグリッド描画。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include "AssetBrowserCommon.hpp"
#include "../../UI/PanelToolbar.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include "../../Tools/TerrainScatter.hpp"
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <array>
#include <span>
#include <fstream>
#include <utility>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::editor {

namespace {

/// @brief 種別の固定長配列を span にする。KindsOfTypeFilter の表の書き出し用。
/// @param[in] kinds 静的に確保された種別の配列。span はこの配列を借りるので、寿命は呼び出し側が保証する。
/// @return kinds 全体を指す span。
template <std::size_t N>
constexpr std::span<const asset::AssetKind> AsSpan(const std::array<asset::AssetKind, N>& kinds)
{
    return std::span<const asset::AssetKind>(kinds.data(), kinds.size());
}

} // namespace



/// @name 横断検索

bool AssetBrowserPanel::IsGlobalSearchActive() const
{
    return m_searchAllFolders && (m_searchBuf[0] != '\0' || IsTypeFilterActive(TypeFilter::InstanceSet));
}

const std::vector<AssetBrowserPanel::Entry>& AssetBrowserPanel::VisibleEntries() const
{
    return IsGlobalSearchActive() ? m_searchResults : m_entries;
}

std::vector<std::string> AssetBrowserPanel::TypeFilterExtensions() const
{
    // 有効な種別すべての拡張子を連結する (PassesTypeFilter の OR 判定と同じ集合)。
    if (m_typeFilterMask == 0) {
        return {};
    }

    std::vector<std::string> merged;
    for (int type = 1; type < static_cast<int>(TypeFilter::COUNT); ++type) {
        if ((m_typeFilterMask & (1u << type)) == 0) {
            continue;
        }
        const auto exts = ExtensionsForTypeFilter(static_cast<TypeFilter>(type));
        merged.insert(merged.end(), exts.begin(), exts.end());
    }
    return merged;
}

std::vector<std::string> AssetBrowserPanel::ExtensionsForTypeFilter(TypeFilter type)
{
    // MatchesTypeFilter は Entry を受け取る述語で、AssetSearch へ渡すのは拡張子の列。
    // 索引側で先に絞る方が候補を大幅に減らせる (全件を Entry 化してから捨てるのは無駄)。
    // 両者は KindsOfTypeFilter の同じ種別表から作るので、対応は常に揃う。
    std::vector<std::string> extensions;
    for (const asset::AssetKind kind : KindsOfTypeFilter(type)) {
        for (const std::string_view extension : asset::SupportedExtensions(kind)) {
            extensions.emplace_back(extension);
        }
    }
    return extensions;
}

std::span<const asset::AssetKind> AssetBrowserPanel::KindsOfTypeFilter(TypeFilter type)
{
    static constexpr std::array<asset::AssetKind, 1> kScene = { asset::AssetKind::Scene };
    static constexpr std::array<asset::AssetKind, 1> kMaterial = { asset::AssetKind::Material };
    static constexpr std::array<asset::AssetKind, 2> kScript = { asset::AssetKind::CppSource, asset::AssetKind::Script };
    // フォントも «画像として見るもの» として Texture フィルタに入れる。
    static constexpr std::array<asset::AssetKind, 4> kTexture = {
        asset::AssetKind::Texture, asset::AssetKind::CompressedTexture,
        asset::AssetKind::BitmapFont, asset::AssetKind::Font,
    };
    static constexpr std::array<asset::AssetKind, 2> kAudio = { asset::AssetKind::Audio, asset::AssetKind::Synth };
    static constexpr std::array<asset::AssetKind, 2> kMesh = { asset::AssetKind::Model, asset::AssetKind::Mesh };
    static constexpr std::array<asset::AssetKind, 1> kShader = { asset::AssetKind::Shader };
    static constexpr std::array<asset::AssetKind, 1> kPrefab = { asset::AssetKind::Prefab };
    // Animator Controller と Avatar Mask もアニメーション制作物として一緒に絞り込む: 上半身レイヤーを
    // 組むときは .anim / .animcontroller / .mask を行き来するため、同じフィルタで一望できないと
    // 毎回 All に戻すことになる。
    static constexpr std::array<asset::AssetKind, 4> kAnimation = {
        asset::AssetKind::Animation, asset::AssetKind::AnimatorController,
        asset::AssetKind::LegacyAnimatorController, asset::AssetKind::AvatarMask,
    };
    static constexpr std::array<asset::AssetKind, 1> kAsset = { asset::AssetKind::GenericAsset };
    static constexpr std::array<asset::AssetKind, 1> kInstanceSet = { asset::AssetKind::DataAsset };

    switch (type) {
    case TypeFilter::Scene:       return AsSpan(kScene);
    case TypeFilter::Material:    return AsSpan(kMaterial);
    case TypeFilter::Script:      return AsSpan(kScript);
    case TypeFilter::Texture:     return AsSpan(kTexture);
    case TypeFilter::Audio:       return AsSpan(kAudio);
    case TypeFilter::Mesh:        return AsSpan(kMesh);
    case TypeFilter::Shader:      return AsSpan(kShader);
    case TypeFilter::Prefab:      return AsSpan(kPrefab);
    case TypeFilter::Animation:   return AsSpan(kAnimation);
    case TypeFilter::Asset:       return AsSpan(kAsset);
    case TypeFilter::InstanceSet: return AsSpan(kInstanceSet);
    case TypeFilter::All:
    default:                      return {};
    }
}

void AssetBrowserPanel::DrawFilterMenu()
{
    for (int type = 1; type < static_cast<int>(TypeFilter::COUNT); ++type) {
        const TypeFilter filter = static_cast<TypeFilter>(type);
        ImGui::PushID(type);
        bool enabled = IsTypeFilterActive(filter);
        if (ImGui::Checkbox(TypeFilterLabel(filter), &enabled)) {
            ToggleTypeFilter(filter);
        }
        ImGui::PopID();
    }

    ImGui::Separator();
    if (ImGui::MenuItem("Clear All Filters", nullptr, false, m_typeFilterMask != 0)) {
        m_typeFilterMask = 0;
    }
}

void AssetBrowserPanel::DrawFilterChips()
{
    if (m_typeFilterMask == 0) {
        return;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiStyle& st = ImGui::GetStyle();
    const float availWidth = ImGui::GetContentRegionAvail().x;
    float rowStartX = ImGui::GetCursorPosX();

    ImGui::Spacing();
    for (int type = 1; type < static_cast<int>(TypeFilter::COUNT); ++type) {
        const TypeFilter filter = static_cast<TypeFilter>(type);
        if (!IsTypeFilterActive(filter)) {
            continue;
        }

        const char* label = TypeFilterLabel(filter);
        // ピルの幅 = ラベル + 左右パディング + 末尾の × ぶん。
        const float labelW = ImGui::CalcTextSize(label).x;
        const float chipW  = labelW + st.FramePadding.x * 2.0f + ImGui::CalcTextSize(" x").x;
        const float chipH  = ImGui::GetFrameHeight();

        // 行に収まらなくなったら折り返す (種別を全部有効にしても横に溢れさせない)。
        if (ImGui::GetCursorPosX() > rowStartX &&
            ImGui::GetCursorPosX() + chipW > rowStartX + availWidth) {
            ImGui::NewLine();
        }

        ImGui::PushID(type);
        const ImVec2 chipMin = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##chip", { chipW, chipH })) {
            ToggleTypeFilter(filter);
        }
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        const ImVec2 chipMax  = { chipMin.x + chipW, chipMin.y + chipH };
        const float  rounding = chipH * 0.5f;
        // 色はアクセント 1 色。ピルが並ぶ意味は「今この種別で絞っている」であって
        // 種別そのものの識別ではないので、種別ごとに色を変えない。
        // (色分けの意味はフォルダの Set Color に一本化している)
        dl->AddRectFilled(chipMin, chipMax,
                          EditorTheme::ColorU32(ThemeColor::Accent, hovered ? 0.45f : 0.28f),
                          rounding);
        dl->AddRect(chipMin, chipMax, EditorTheme::ColorU32(ThemeColor::Accent, 0.90f),
                    rounding, 0, 1.0f);
        dl->AddText({ chipMin.x + st.FramePadding.x, chipMin.y + st.FramePadding.y },
                    IM_COL32(245, 246, 250, 255), label);
        dl->AddText({ chipMin.x + st.FramePadding.x + labelW, chipMin.y + st.FramePadding.y },
                    IM_COL32(245, 246, 250, hovered ? 255 : 150), " x");
        if (hovered) {
            ImGui::SetTooltip("クリックで %s フィルタを外す", label);
        }
        ImGui::PopID();

        ImGui::SameLine(0.0f, st.ItemSpacing.x);
    }
    ImGui::NewLine();
}

void AssetBrowserPanel::RefreshSearchResults()
{
    const std::string query(m_searchBuf.data());
    const int typeFilter = static_cast<int>(m_typeFilterMask);

    // 検索語もフィルタも変わっていなければ組み直さない: 毎フレーム数千件を走査すると、
    // 入力していない間もフレーム時間を食う。
    if (query == m_searchResultsQuery && typeFilter == m_searchResultsTypeFilter
        && m_searchIndexRevision == AssetSearch::Revision()) {
        return;
    }

    m_searchResultsQuery      = query;
    m_searchResultsTypeFilter = typeFilter;
    m_searchIndexRevision = AssetSearch::Revision();
    m_searchResults.clear();
    InvalidateListCache();

    if (query.empty() && !IsTypeFilterActive(TypeFilter::InstanceSet)) {
        return;
    }

    // 表示件数の上限。これを超えるヒットは絞り込みを促す: グリッドは ImGuiListClipper で
    // 間引くが Entry の構築自体は全件走るため、上限が無いと曖昧な 1 文字検索で数千件を組み立てる。
    constexpr std::size_t MAX_SEARCH_RESULTS = 500;

    const std::vector<std::string> extensions = TypeFilterExtensions();
    m_searchQuery.Update(query, extensions, MAX_SEARCH_RESULTS);
    const auto& hits = m_searchQuery.Results();

    m_searchResults.reserve(hits.size());
    for (const auto& hit : hits) {
        // Asset Browser の表示規則 (生成物・中間物を隠す) は横断検索でも適用する: 索引は
        // 「参照されうるファイル」を広く持つが、ブラウザに出すのはユーザーが直接編集・選択する対象だけ。
        if (!ShouldDisplayEntry(hit.entry.absolutePath, hit.entry.filename, false)) {
            continue;
        }

        Entry entry;
        entry.path  = hit.entry.absolutePath;
        entry.name  = hit.entry.filename;
        entry.ext   = hit.entry.extension;
        entry.isDir = false;
        entry.isInstanceSet = asset::ClassifyAssetExtension(entry.ext) == asset::AssetKind::DataAsset
            && IsInstanceSetFile(entry.path);
        if (!PassesTypeFilter(entry)) {
            continue;
        }
        m_searchResults.push_back(std::move(entry));
    }
}

void AssetBrowserPanel::OnRenderContent(EditorContext& ctx)
{
    FBZZ_PROFILE_SCOPE("AssetBrowser::Content");
    if (m_listMetadataGeneration != ctx.assetBrowserMetadataGeneration) {
        m_listMetadataGeneration = ctx.assetBrowserMetadataGeneration;
        InvalidateListCache();
        m_searchResultsQuery.clear();
        m_searchResultsTypeFilter = -1;
    }
    // フォーカスの申告は IPanel::OnRender が GetHotkeyScope() を見て行う。
    // Asset Browser は複数開けるが、フォーカスを持てるのはそのうち 1 枚だけなので、
    // «どれか 1 枚でも» を自前で OR する必要はない。
    HandleClipboardShortcuts(ctx);

    DrawImportSettingsModal(ctx);

    // Complete one bounded asynchronous CPU thumbnail job without waiting on the renderer thread.
    {
        FBZZ_PROFILE_SCOPE("AssetBrowser::TextureQueue");
        DrainTexLoadQueue(ctx);
    }

    {
        FBZZ_PROFILE_SCOPE("AssetBrowser::UpdateMounts");
        UpdateMounts(ctx);
    }

    // 一発フラグを世代番号へ移し替えてから、自分がまだ適用していない世代なら作り直す。
    // こうすると何枚開いていても、また閉じていた枚が開き直されたときも、
    // 同じ変更をちょうど 1 回ずつ反映できる。
    if (ctx.requests.Take<request::RefreshAssetBrowser>()) {
        ++ctx.assetBrowserRefreshGeneration;
    }
    if (m_appliedRefreshGeneration != ctx.assetBrowserRefreshGeneration) {
        m_appliedRefreshGeneration = ctx.assetBrowserRefreshGeneration;
        RefreshDirectory();
        // 横断検索の結果も作り直す (アセットが増減している可能性があるため)。
        m_searchResultsQuery.clear();
        m_searchResultsTypeFilter = -1;
    }

    // Inspector 等の参照欄クリック → そのアセットのフォルダへ移動して選択する。Refresh の後に置く:
    // Reveal は自前で RefreshDirectory を呼ぶため、直後に一括 Refresh が走ると展開した
    // サブアセットまで組み直され、選択位置の計算がやり直しになる。
    HandleRevealRequest(ctx);

    // 横断検索の索引はプロジェクトルート基準。ルートが変わったときだけ再構築される。
    AssetSearch::SetProjectRoot(ctx.projectRoot);

    const float paneH = ImGui::GetContentRegionAvail().y;
    const float width = ImGui::GetContentRegionAvail().x;
    const float treeLimit = std::max(1.0f, width * 0.4f);
    const float treeWidth = std::min(m_treeWidth, treeLimit);
    // 一覧に検索欄と最低 2 枚のタイルを置けなくなる幅で、ツリーを呼び出し式にする。
    const float minimumContent = std::max(22.0f * ImGui::GetFontSize(), 2.0f * m_iconSize + 12.0f);
    const bool narrow = width - treeWidth - 6.0f < minimumContent;
    if (!narrow) {
        if (ImGui::BeginChild("##tree", {treeWidth, paneH}, true)) {
            DrawFolderNavigator(ctx);
        }
        ImGui::EndChild();
        ImGui::SameLine(0.0f, 0.0f);
        DrawTreeSplitter(treeWidth, treeLimit, paneH);
        ImGui::SameLine(0.0f, 0.0f);
    }

    // 右ペイン: コンテンツエリア
    ImGui::BeginChild("##content", { 0.0f, paneH }, false);
    // ディレクトリ移動後にスクロールをトップへ戻す: 深いディレクトリで下にスクロールした後に
    // 親へ戻ると、前のスクロール位置が残りトップにある Fonts 等が見えなくなる。
    if (m_resetScroll) {
        ImGui::SetScrollY(0.0f);
        m_resetScroll = false;
    }
    const ImVec2 contentMin = ImGui::GetWindowPos();
    const ImVec2 contentMax = {
        contentMin.x + ImGui::GetWindowSize().x,
        contentMin.y + ImGui::GetWindowSize().y
    };
    const ImGuiID contentDropId = ImGui::GetID("##content_drop_target");

    // Windows Explorer と同じく、通常ホイールは一覧スクロール、Ctrl+ホイールは表示サイズ変更に使う:
    // Size スライダーが検索欄を圧迫していたため、ポインターを一覧から離さず調整できる操作へ移した。
    const ImGuiIO& io = ImGui::GetIO();
    if (m_viewMode == ViewMode::Grid && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)
        && io.KeyCtrl && std::fabs(io.MouseWheel) > 0.001f) {
        m_iconSize = std::clamp(m_iconSize + io.MouseWheel * 8.0f, 56.0f, 132.0f);
    }

    // パンくずリスト
    if (narrow) {
        const toolbar::Action folders{"##folder_navigator", icons::kFolder, "/", LOCT("Browse folders")};
        if (folders.Draw(true)) {
            ImGui::OpenPopup("##folders");
        }
        const ImVec2 viewport = ImGui::GetWindowViewport()->WorkSize;
        const float font = ImGui::GetFontSize();
        ImGui::SetNextWindowSizeConstraints({std::min(13.0f * font, viewport.x), 0.0f},
                                            {std::min(26.0f * font, viewport.x), std::min(25.0f * font, viewport.y)});
        if (ImGui::BeginPopup("##folders")) {
            const auto before = m_currentPath;
            DrawFolderNavigator(ctx);
            if (m_currentPath != before) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
    }
    DrawBreadcrumb(ctx);

    {
        FBZZ_PROFILE_SCOPE("AssetBrowser::Toolbar");
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const int activeFilters = std::popcount(m_typeFilterMask);
        char filters[96];
        if (activeFilters) {
            std::snprintf(filters, sizeof(filters), "%s (%d)###asset_filters", LOCT("Filters"), activeFilters);
        } else {
            std::snprintf(filters, sizeof(filters), "%s###asset_filters", LOCT("Filters"));
        }
        const char* scope = m_searchAllFolders ? LOCT("All Assets") : LOCT("This Folder");
        const auto& scopeGlyph = m_searchAllFolders ? icons::kWorld : icons::kFolder;
        const bool dirty = AssetDirtyRegistry::HasAny();
        char save[96]{};
        if (dirty)
            std::snprintf(save, sizeof(save), "%s (%d)###asset_save", LOCT("Save"),
                          static_cast<int>(AssetDirtyRegistry::GetAll().size()));
        const toolbar::Action scopeAction{scope, scopeGlyph, "/", LOCT("Switch between this folder and the entire project.")};
        const toolbar::Action filterAction{filters, icons::kFilter, "F", LOCT("Filters")};
        const toolbar::Action createAction{LOC("Create"), icons::kAdd, "+", LOCT("Create")};
        const toolbar::Action viewAction{LOC("View"), icons::kGrid, "#", LOCT("View")};
        const toolbar::Action saveAction{save, icons::kSave, "S", LOCT("Save")};
        const auto actionsWidth = [&](bool compact) {
            return scopeAction.Width(compact) + filterAction.Width(compact) + createAction.Width(compact)
                 + viewAction.Width(compact) + 4.0f * spacing + (dirty ? saveAction.Width(compact) + spacing : 0.0f);
        };
        const float available = ImGui::GetContentRegionAvail().x;
        const float minSearch = 14.0f * ImGui::GetFontSize();
        const bool compact = available < actionsWidth(false) + minSearch;
        const float compactActions = actionsWidth(true);
        const float createExtra = createAction.Width(false) - createAction.Width(true);
        const float filterExtra = filterAction.Width(false) - filterAction.Width(true);
        const bool compactCreate = compact && available < minSearch + compactActions + createExtra;
        const bool compactFilter = compact && available < minSearch + compactActions + createExtra + filterExtra;
        const float actions = actionsWidth(compact)
                            + (compact && !compactCreate ? createExtra : 0.0f)
                            + (compact && !compactFilter ? filterExtra : 0.0f);
        const float searchWidth = available >= actions + 5.0f * ImGui::GetFontSize() ? available - actions : available;
        toolbar::SearchField("##search", m_searchAllFolders ? "Search all assets..." : "Search this folder...",
                             m_searchBuf.data(), m_searchBuf.size(), searchWidth);

        toolbar::SameLineIfFits(scopeAction.Width(compact));
        const bool wasGlobal = m_searchAllFolders;
        if (wasGlobal) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        ImGui::PushID("asset_scope");
        if (scopeAction.Draw(compact)) {
            m_searchAllFolders = !wasGlobal;
            m_searchResultsQuery.clear();
            m_searchResultsTypeFilter = -1;
        }
        ImGui::PopID();
        if (wasGlobal) {
            ImGui::PopStyleColor();
        }

        toolbar::SameLineIfFits(filterAction.Width(compactFilter));
        if (activeFilters) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        if (filterAction.Draw(compactFilter)) {
            ImGui::OpenPopup("##type_filters");
        }
        if (activeFilters) {
            ImGui::PopStyleColor();
        }
        if (ImGui::BeginPopup("##type_filters")) {
            DrawFilterMenu();
            ImGui::EndPopup();
        }
        toolbar::SameLineIfFits(createAction.Width(compactCreate));
        if (createAction.Draw(compactCreate)) {
            ImGui::OpenPopup("##create_asset");
        }
        if (ImGui::BeginPopup("##create_asset")) {
            DrawCreateMenu(ctx, m_currentPath);
            ImGui::EndPopup();
        }

        toolbar::SameLineIfFits(viewAction.Width(compact));
        if (viewAction.Draw(compact)) {
            ImGui::OpenPopup("##asset_view");
        }
        if (ImGui::BeginPopup("##asset_view")) {
            if (ImGui::MenuItem(LOC("Grid"), nullptr, m_viewMode == ViewMode::Grid)) {
                m_viewMode = ViewMode::Grid;
            }
            if (ImGui::MenuItem(LOC("List"), nullptr, m_viewMode == ViewMode::List)) {
                m_viewMode = ViewMode::List;
            }
            if (m_viewMode == ViewMode::Grid) {
                ImGui::SetNextItemWidth(10.0f * ImGui::GetFontSize());
                ImGui::SliderFloat(LOC("Thumbnail size"), &m_iconSize, 56.0f, 132.0f, "%.0f");
                ImGui::SetItemTooltip("%s", LOCT("Ctrl + mouse wheel also changes thumbnail size."));
                if (!IsGlobalSearchActive() && ImGui::BeginMenu(LOC("Sort by"))) {
                    constexpr const char* names[] = { "Name (A-Z)", "Name (Z-A)", "Type", "Newest first" };
                    for (int i = 0; i < IM_ARRAYSIZE(names); ++i) {
                        const auto mode = static_cast<SortMode>(i);
                        if (ImGui::MenuItem(LOC(names[i]), nullptr, m_sortMode == mode)) {
                            m_sortMode = mode;
                            RefreshDirectory();
                        }
                    }
                    ImGui::EndMenu();
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(LOC("Refresh"))) {
                RefreshDirectory();
            }
            if (IsGlobalSearchActive()) {
                ImGui::TextDisabled(LOCT("%d results"), static_cast<int>(m_searchResults.size()));
            } else {
                const int dirs = static_cast<int>(std::count_if(m_entries.begin(), m_entries.end(),
                    [](const Entry& entry) { return entry.isDir; }));
                ImGui::TextDisabled(LOCT("%d files, %d folders"), static_cast<int>(m_entries.size()) - dirs, dirs);
            }
            ImGui::EndPopup();
        }
        if (dirty) {
            toolbar::SameLineIfFits(saveAction.Width(compact));
            if (saveAction.Draw(compact)) {
                m_showSaveModifiedDialog = true;
            }
        }
    }

    DrawSaveModifiedDialog();

    // 有効なフィルタを、種別色のピルとしてツールバー直下に並べる。
    DrawFilterChips();
    DrawTerrainPaintAction(ctx);

    ImGui::Separator();

    // 横断検索が有効なら結果を組み直す (検索語 / フィルタが変わったときのみ実走)。
    {
        FBZZ_PROFILE_SCOPE("AssetBrowser::SearchRefresh");
        RefreshSearchResults();
    }

    const std::string filter(m_searchBuf.data());
    const bool globalSearch = IsGlobalSearchActive();
    const std::vector<Entry>& entries = VisibleEntries();

    if (m_viewMode == ViewMode::List) {
        DrawListView(ctx, filter);
    } else {
        const float padding  = 12.0f;
        const float avail    = ImGui::GetContentRegionAvail().x;
        const int   cols     = std::max(1, static_cast<int>((avail + padding) / (m_iconSize + padding)));
        const float rowH     = m_iconSize + ImGui::GetFrameHeight() + 2.0f * ImGui::GetStyle().ItemSpacing.y;

        std::vector<size_t> visIndices;
        {
            FBZZ_PROFILE_SCOPE("AssetBrowser::FilterGrid");
            for (size_t i = 0; i < entries.size(); ++i) {
                const auto& e = entries[i];
                // 横断検索の結果は AssetSearch 側で名前・タイプとも絞り済み。
                // ここで再度フィルタすると、部分列一致でヒットした項目まで落ちてしまう。
                if (!globalSearch) {
                    if (!filter.empty() && !util::StringUtils::ContainsCI(e.name, filter)) {
                        continue;
                    }
                    if (!PassesTypeFilter(e)) {
                        continue;
                    }
                }
                visIndices.push_back(i);
            }
        }

        if (visIndices.empty() && (!filter.empty() || m_typeFilterMask)) {
            ImGui::TextDisabled("%s", LOCT("No matching assets"));
        }

        const int totalRows = cols > 0
            ? static_cast<int>((visIndices.size() + cols - 1) / cols)
            : 0;

        // Reveal 要求の対象を表示範囲へ入れる: グリッドは ImGuiListClipper で間引くため、対象タイルが
        // 画面外だと描かれず SetScrollHereY を呼ぶ機会がない。可視インデックス列から行番号を割り出し、
        // ビューの中央へ来るようスクロール量を直接指定する。
        if (!m_scrollToPath.empty()) {
            for (size_t visible = 0; visible < visIndices.size(); ++visible) {
                if (entries[visIndices[visible]].path != m_scrollToPath) {
                    continue;
                }
                const float targetY = static_cast<float>(visible / static_cast<size_t>(cols)) * rowH;
                const float centered = targetY - (ImGui::GetContentRegionAvail().y - rowH) * 0.5f;
                ImGui::SetScrollY(std::max(0.0f, centered));
                break;
            }
            // 一覧に無かった場合も要求は捨てる (フィルタ・展開状態が合わないだけで、
            // 毎フレーム走査し続ける理由にはならない)。
            m_scrollToPath.clear();
        }

        // 展開した親アセット + 直後に並ぶサブアセット群を 1 本の帯として描くための判定。サブアセットは
        // RefreshDirectory が親の直後へ挿入するため、帯の範囲は「展開中の親から、連続する isSubAsset
        // が途切れるまで」という並び順だけで決まる (パス命名には依存させない)。横断検索の結果は
        // サブアセットを展開しないため、帯は常に無効。
        const auto isBandParent = [this, &entries, globalSearch](size_t entryIndex) {
            if (globalSearch) {
                return false;
            }
            const Entry& en = entries[entryIndex];
            return !en.isDir && !en.isSubAsset && en.hasSubAssets &&
                   m_expandedAssets.contains(en.path);
        };
        const auto inBand = [&entries, &isBandParent, globalSearch](size_t entryIndex) {
            if (globalSearch) {
                return false;
            }
            return entries[entryIndex].isSubAsset || isBandParent(entryIndex);
        };

        FBZZ_PROFILE_SCOPE("AssetBrowser::DrawGrid");
        ImGuiListClipper clipper;
        clipper.Begin(totalRows, rowH);
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                for (int c = 0; c < cols; ++c) {
                    const int idx = row * cols + c;
                    if (idx >= static_cast<int>(visIndices.size())) {
                        break;
                    }
                    if (c > 0) {
                        ImGui::SameLine(0.0f, padding);
                    }

                    const size_t entryIndex = visIndices[idx];
                    SubAssetBand band;
                    if (inBand(entryIndex)) {
                        band.active   = true;
                        band.isParent = isBandParent(entryIndex);
                        // 隣接するサブアセットの帯は、両側からセルの間隔の半分ずつ延ばして接続する。
                        band.bleed = padding * 0.5f;
                        const bool continuesLeft = entries[entryIndex].isSubAsset &&
                                                   idx > 0 && inBand(visIndices[idx - 1]);
                        // 右へ続く = 次の可視エントリがサブアセット (= 自分の子か兄弟)。
                        const bool continuesRight = idx + 1 < static_cast<int>(visIndices.size()) &&
                                                    entries[visIndices[idx + 1]].isSubAsset;
                        // 同じ行なら接合、行端なら折り返し。どちらも角は閉じないが、
                        // 矩形を伸ばすのは接合のときだけ (行端に余白を作らない)。
                        band.joinLeft  = continuesLeft  && c > 0;
                        band.wrapLeft  = continuesLeft  && c == 0;
                        band.joinRight = continuesRight && c < cols - 1;
                        band.wrapRight = continuesRight && c == cols - 1;
                    }

                    ImGui::BeginGroup();
                    DrawEntry(entries[entryIndex], ctx, band);
                    ImGui::EndGroup();
                }
            }
        }
        clipper.End();
    }

    DrawFindRefsPopup(ctx);

    // ループ外でナビゲートを処理
    if (!m_pendingNavigate.empty()) {
        m_currentPath = util::FileSystem::NormalizePathSeparators(std::move(m_pendingNavigate));
        m_pendingNavigate.clear();
        RefreshDirectory();
    }

    // fzasset 展開トグル後の遅延 Refresh
    if (m_assetExpandDirty) {
        m_assetExpandDirty = false;
        RefreshDirectory();
    }

    // 一覧テーブルの子ウィンドウで行が無い場所も、表示中のフォルダを対象にする。
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
        !ImGui::IsAnyItemHovered()) {
        ImGui::OpenPopup("##content_ctx");
    }
    if (ImGui::BeginPopup("##content_ctx")) {
        const auto directory = m_currentPath;
        widgets::LabelEllipsis(NormalizeAssetPath(directory).c_str(), ImGui::GetFontSize() * 20.0f);
        ImGui::Separator();
        DrawFolderDestinationMenu(ctx, directory);
        ImGui::Separator();
        if (ImGui::MenuItem(LOC("Refresh"))) {
            m_pendingMenuAction = [this] { RefreshDirectory(); };
        }
        DrawAssetLocationMenu(ctx, directory);
        ImGui::EndPopup();
    }

    // ヒエラルキーからエンティティをドロップ → Prefab 化
    if (ImGui::BeginDragDropTargetCustom(ImRect(contentMin, contentMax), contentDropId)) {
        if (SaveHierarchyPayloadAsPrefab(
                ImGui::AcceptDragDropPayload("FBZZ_HIERARCHY_ENTITY"), ctx, m_currentPath)) {
            RefreshDirectory();
        }
        // 空白領域へのドロップは現在フォルダへの移動として扱う: フォルダが表示されていない検索結果 /
        // List 表示でも移動先を失わないため。
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
            std::string sourcePath;
            if (ReadAssetDragPayload(p, sourcePath)) {
                QueueAssetMove(sourcePath, m_currentPath);
            }
        }
        ImGui::EndDragDropTarget();
    }

    // 選択 FBX の内容プレビュー
    DrawFbxContents(ctx);

    ImGui::EndChild();

    // ドロップ先フォルダの当たり判定が全て終わった後にコピーを確定する: ツリー / グリッドの
    // 各フォルダ描画で m_externalDrop.targetDir が決まり、いずれにもヒットしなければ
    // 現在フォルダへ取り込まれる。
    if (m_externalDrop.active) {
        FinalizeExternalDrop();
    }
    FinalizePendingAssetMove(ctx);
    if (m_pendingMenuAction) {
        auto action = std::exchange(m_pendingMenuAction, {});
        action();
    }
}

void AssetBrowserPanel::DrawFolderNavigator(EditorContext& ctx)
{
    // セクション見出し (FAVORITES / FOLDERS) を控えめなラベルで描く小ヘルパー。
    const auto sectionHeader = [](const char* label) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextMuted));
        ImGui::TextUnformatted(LOCT(label));
        ImGui::PopStyleColor();
        ImGui::Separator();
    };

    // Favorites セクション
    if (!ctx.assetBrowserBookmarks.empty()) {
        sectionHeader("FAVORITES");
        for (const auto& bk : ctx.assetBrowserBookmarks) {
            ImGui::PushID(bk.c_str());
            const std::string label = util::FileSystem::GetFilename(bk).empty()
                ? bk : util::FileSystem::GetFilename(bk);
            const bool sel = util::FileSystem::SamePathText(m_currentPath, bk);
            // 先頭に星を付けてお気に入りであることを示す。
            ImGui::PushStyleColor(ImGuiCol_Text, sel
                ? ImGui::GetStyleColorVec4(ImGuiCol_Text)
                : EditorTheme::Color(ThemeColor::Warning));
            const std::string row = "\xe2\x98\x85 " + label;
            if (ImGui::Selectable(row.c_str(), sel, ImGuiSelectableFlags_SpanAllColumns)) {
                if (util::FileSystem::Exists(bk)) {
                    m_currentPath = bk;
                    RefreshDirectory();
                }
            }
            ImGui::PopStyleColor();
            DrawEntryContextMenu(Entry{.path = bk, .name = label, .isDir = true}, ctx, false);
            ImGui::PopID();
        }
    }

    // 見出しの行の右端に、ファイルまで木に並べるかのトグルを置く: sectionHeader は見出しの直後に
    // Separator を引くため SameLine で並べると罫線の後ろになり使えない。設定はツリーの内容を
    // 変えるものなので、グリッド側のツールバーではなくツリーの持ち物として置く。
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextMuted));
        ImGui::TextUnformatted(LOCT("Folders"));
        ImGui::PopStyleColor();

        // 状態を控える: Push と Pop の条件に m_treeShowFiles を直接使うと、間に挟まるボタンが
        // その値を反転させ、push していない色を pop (またはその逆) してスタックが壊れて落ちる。
        const bool showFiles = m_treeShowFiles;
        const toolbar::Action files{LOC("Show files"), icons::kDocument, "F", LOCT("Include files in the folder tree.")};
        const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + files.Width(true) <= right) {
            ImGui::SameLine();
            ImGui::SetCursorScreenPos({right - files.Width(true), ImGui::GetCursorScreenPos().y});
        }
        if (showFiles) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        if (files.Draw(true)) {
            m_treeShowFiles = !showFiles;
        }
        if (showFiles) {
            ImGui::PopStyleColor();
        }
        ImGui::Separator();
    }

    ImGuiTreeNodeFlags rootFlags = ImGuiTreeNodeFlags_OpenOnArrow
                                 | ImGuiTreeNodeFlags_SpanAvailWidth
                                 | ImGuiTreeNodeFlags_DefaultOpen;
    const bool rootIsCurrent = util::FileSystem::SamePathText(m_currentPath, m_rootPath);
    if (rootIsCurrent) {
        rootFlags |= ImGuiTreeNodeFlags_Selected;
    }

    // 現在フォルダはアクセント色の塗りで強調する (既定の薄い選択色より目立たせる)。
    if (rootIsCurrent) {
        ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
    }
    bool rootOpen = DrawFolderNode("##root", "Assets", rootFlags);
    if (rootIsCurrent) {
        ImGui::PopStyleColor();
    }
    // エクスプローラーからのドロップが Assets ルート行に落ちたらルートを取り込み先にする。
    ConsiderExternalDropTarget(m_rootPath, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
        m_currentPath = m_rootPath;
        RefreshDirectory();
    }
    DrawEntryContextMenu(Entry{.path = m_rootPath, .name = "Assets", .isDir = true}, ctx, false);
    // Assets ルートへのドロップ
    if (ImGui::BeginDragDropTarget()) {
        if (SaveHierarchyPayloadAsPrefab(
                ImGui::AcceptDragDropPayload("FBZZ_HIERARCHY_ENTITY"), ctx, m_rootPath)) {
            RefreshDirectory();
        }
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
            std::string sourcePath;
            if (ReadAssetDragPayload(p, sourcePath)) {
                QueueAssetMove(sourcePath, m_rootPath);
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (rootOpen) {
        {
            FBZZ_PROFILE_SCOPE("AssetBrowser::FolderTree");
            DrawFolderTree(m_rootPath, ctx);
        }
        ImGui::TreePop();
    }

    // EXTERNAL: マウント (外部ソースフォルダ) を専用セクションに分離
    // 由来が異なる外部フォルダは見出しで分ける (以前は Assets ツリーの子に混ぜていた)。
    if (!m_mounts.empty()) {
        sectionHeader("EXTERNAL");
        for (const AssetMount& mount : m_mounts) {
            ImGui::PushID(mount.path.c_str());
            ImGuiTreeNodeFlags mflags = ImGuiTreeNodeFlags_OpenOnArrow
                                      | ImGuiTreeNodeFlags_SpanAvailWidth;
            const bool mCurrent = util::FileSystem::SamePathText(m_currentPath, mount.path);
            if (mCurrent) {
                mflags |= ImGuiTreeNodeFlags_Selected;
            }
            if (mCurrent) {
                ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
            }
            // 表示名は Assets 側の仮想名、ID は実パスにして同名マウントでも衝突しない。
            const bool mOpen = DrawFolderNode(mount.path.c_str(), mount.name.c_str(), mflags);
            if (mCurrent) {
                ImGui::PopStyleColor();
            }
            ConsiderExternalDropTarget(mount.path, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
                m_currentPath = mount.path;
                RefreshDirectory();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s\n\nExternal source folder mounted under Assets", mount.path.c_str());
            }
            DrawEntryContextMenu(Entry{.path = mount.path, .name = mount.name, .isDir = true, .isMount = true}, ctx, false);
            // 外部フォルダへのドロップ → そのフォルダへ Prefab 保存
            if (ImGui::BeginDragDropTarget()) {
                if (SaveHierarchyPayloadAsPrefab(
                        ImGui::AcceptDragDropPayload("FBZZ_HIERARCHY_ENTITY"), ctx, mount.path)) {
                    RefreshDirectory();
                }
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
                    std::string sourcePath;
                    if (ReadAssetDragPayload(p, sourcePath)) {
                        QueueAssetMove(sourcePath, mount.path);
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (mOpen) {
                {
                    FBZZ_PROFILE_SCOPE("AssetBrowser::FolderTree");
                    DrawFolderTree(mount.path, ctx);
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }
}

void AssetBrowserPanel::DrawTreeSplitter(float width, float limit, float height)
{
    // スプリッター: 左ツリーの幅をドラッグで可変にする
    ImGui::InvisibleButton("##tree_splitter", { 6.0f, height });
    const bool splitActive = ImGui::IsItemActive();
    if (ImGui::IsItemHovered() || splitActive) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    if (splitActive) {
        // 永続化は OnSaveSettings が担当する (パネルごとに別々の値を持つため)。
        m_treeWidth = std::clamp(width + ImGui::GetIO().MouseDelta.x,
                                 std::min(140.0f, limit), std::min(420.0f, limit));
    }
    {
        // ホバー / ドラッグ中だけアクセント色の縦線を見せる。
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetItemRectMin();
        const ImVec2 p1 = ImGui::GetItemRectMax();
        const float  cx = (p0.x + p1.x) * 0.5f;
        const ImU32  col = (ImGui::IsItemHovered() || splitActive)
            ? ImGui::GetColorU32(ImGuiCol_SeparatorHovered)
            : ImGui::GetColorU32(ImGuiCol_Separator);
        dl->AddLine({ cx, p0.y + 2.0f }, { cx, p1.y - 2.0f }, col, 1.5f);
    }
}

void AssetBrowserPanel::DrawBreadcrumb(EditorContext&)
{
    struct Crumb { std::string label; std::string path; };
    std::vector<Crumb> crumbs;

    const std::string cur = util::FileSystem::NormalizePathSeparators(m_currentPath);
    const std::string root = util::FileSystem::NormalizePathSeparators(m_rootPath);

    std::string walk = cur;
    while (true) {
        if (util::FileSystem::SamePathText(walk, root)) {
            crumbs.push_back({ "Assets", root });
            break;
        }
        // 外部マウントはディスク上の親へ辿らず、Assets の直下へ接続する。
        bool isMountRoot = false;
        for (const AssetMount& mount : m_mounts) {
            if (util::FileSystem::SamePathText(walk, mount.path)) {
                crumbs.push_back({ mount.name, walk });
                crumbs.push_back({ "Assets", root });
                isMountRoot = true;
                break;
            }
        }
        if (isMountRoot) {
            break;
        }
        crumbs.push_back({ util::FileSystem::GetFilename(walk), walk });
        const size_t pos = walk.find_last_of('/');
        if (pos == std::string::npos) {
            break;
        }
        walk = walk.substr(0, pos);
    }
    std::reverse(crumbs.begin(), crumbs.end());

    if (crumbs.empty()) {
        return;
    }
    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const auto& current = crumbs.back();
    const auto textSize = ImGui::CalcTextSize(current.label.c_str());
    if (crumbs.size() > 1) {
        const toolbar::Action up{"##parent", icons::kUp, "^", LOCT("Go up one folder")};
        if (available >= 7.0f * ImGui::GetFontSize()) {
            if (up.Draw(true)) {
                m_currentPath = ParentPath();
                RefreshDirectory();
            }
            ImGui::SameLine(0.0f, gap);
        }

        const float separator = ImGui::CalcTextSize("/").x + 2.0f * gap;
        float totalWidth = textSize.x;
        for (std::size_t i = 0; i + 1 < crumbs.size(); ++i) {
            totalWidth += toolbar::ButtonWidth(crumbs[i].label.c_str()) + separator;
        }
        if (totalWidth > ImGui::GetContentRegionAvail().x) {
            const toolbar::Action ancestors{"##ancestors", icons::kDetail, "...", LOCT("Parent folders")};
            if (ancestors.Draw(true)) {
                ImGui::OpenPopup("##ancestor_list");
            }
            if (ImGui::BeginPopup("##ancestor_list")) {
                for (std::size_t i = 0; i + 1 < crumbs.size(); ++i) {
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::MenuItem(crumbs[i].label.c_str())) {
                        m_currentPath = crumbs[i].path;
                        RefreshDirectory();
                    }
                    ImGui::PopID();
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine(0.0f, gap);
        } else {
            for (std::size_t i = 0; i + 1 < crumbs.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Button(crumbs[i].label.c_str())) {
                    m_currentPath = crumbs[i].path;
                    RefreshDirectory();
                }
                ImGui::PopID();
                ImGui::SameLine(0.0f, gap);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("/");
                ImGui::SameLine(0.0f, gap);
            }
        }
    }
    const float width = std::max(1.0f, std::min(textSize.x, ImGui::GetContentRegionAvail().x));
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy({width, ImGui::GetFrameHeight()});
    const ImVec2 max = ImGui::GetItemRectMax();
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), {pos.x, pos.y + ImGui::GetStyle().FramePadding.y},
                              max, max.x, current.label.data(), current.label.data() + current.label.size(), &textSize);
    ImGui::SetItemTooltip("%s", cur.c_str());
}

bool AssetBrowserPanel::IsInstanceSetFile(const std::string& path)
{
    const asset::AssetKind kind = asset::ClassifyAssetPath(path);
    if (kind == asset::AssetKind::TerrainPaint || kind == asset::AssetKind::MeshInstances) {
        return true;
    }
    // Native writers place the top-level type before arrays or at the end. Avoid reading all placements for filtering.
    std::ifstream file(util::FileSystem::PathFromUtf8(path), std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    constexpr std::streamoff PROBE_BYTES = 4096;
    const std::streamoff size = file.tellg();
    if (size <= 0) {
        return false;
    }
    const auto readType = [&](std::streamoff offset) {
        std::string bytes(static_cast<size_t>(std::min(size, PROBE_BYTES)), '\0');
        file.seekg(offset);
        file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        std::string_view lines(bytes.data(), static_cast<size_t>(file.gcount()));
        if (offset != 0) {
            const auto newline = lines.find('\n');
            if (newline == std::string_view::npos) {
                return false;
            }
            lines.remove_prefix(newline + 1);
        }
        while (!lines.empty()) {
            const auto newline = lines.find('\n');
            auto line = lines.substr(0, newline);
            if (const auto start = line.find_first_not_of(" \t"); start != std::string_view::npos) {
                line.remove_prefix(start);
                if (line.starts_with("type")) {
                    line.remove_prefix(4);
                    if (const auto equals = line.find_first_not_of(" \t");
                        equals != std::string_view::npos && line[equals] == '=') {
                        line.remove_prefix(equals + 1);
                        const auto quote = line.find_first_not_of(" \t");
                        if (quote != std::string_view::npos && (line[quote] == '\'' || line[quote] == '"')) {
                            const auto end = line.find(line[quote], quote + 1);
                            if (end != std::string_view::npos) {
                                return line.substr(quote + 1, end - quote - 1) == asset::InstanceSetAsset::TYPE_NAME;
                            }
                        }
                    }
                }
            }
            if (newline == std::string_view::npos) {
                break;
            }
            lines.remove_prefix(newline + 1);
        }
        return false;
    };
    return readType(0) || (size > PROBE_BYTES && readType(size - PROBE_BYTES));
}

void AssetBrowserPanel::DrawTerrainPaintAction(EditorContext& ctx)
{
    if (!ctx.terrainTool || !ctx.activeScene || (ctx.playMode && !ctx.playMode->IsInEditor())) {
        return;
    }
    std::vector<std::string> paths;
    const auto add = [&](const std::string& path) {
        if (!util::FileSystem::IsChildPathText(path, m_rootPath)) {
            return;
        }
        if (!asset::IsInstanceSetCandidateKind(asset::ClassifyAssetPath(path))) {
            return;
        }
        const auto hint = NormalizeAssetPath(path);
        if (hint.starts_with("Assets/Terrain/Scatter/Painted/")) {
            return;
        }
        const auto& entries = VisibleEntries();
        const auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) { return entry.path == path; });
        if (found != entries.end() ? found->isInstanceSet : IsInstanceSetFile(path)) {
            paths.push_back(path);
        }
    };
    if (m_selectedPaths.empty()) {
        add(ctx.selectedAssetPath);
    } else for (const auto& path : m_selectedPaths) {
        add(path);
    }
    if (paths.empty()) {
        if (IsTypeFilterActive(TypeFilter::InstanceSet)) {
            ImGui::TextDisabled("Ctrl+click to mix. Switch to All Assets to browse the whole project.");
        }
        return;
    }
    const std::string label = "Paint on Terrain (" + std::to_string(paths.size()) + ")";
    ImGui::BeginDisabled(paths.size() > TERRAIN_SCATTER_PALETTE_LIMIT);
    if (ImGui::Button(label.c_str())) {
        std::sort(paths.begin(), paths.end());
        auto sources = OpData::MakeArray();
        for (const auto& path : paths) {
            const auto guid = asset::AssetDatabase::GuidFromPath(path);
            if (!guid.empty()) {
                sources.Push(OpData("guid:" + guid + "|" + NormalizeAssetPath(path)));
            }
        }
        OpArgs args;
        args.Set("sources", std::move(sources));
        const auto result = InvokeOperator(ctx, "terrain.select_paint_palette", args);
        m_terrainPaintStatus = result.ok ? std::string{} : result.message;
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Send these assets to the terrain brush. Ctrl+click to select multiple assets.");
    if (ImGui::GetContentRegionAvail().x > 420.0f) {
        ImGui::SameLine();
        ImGui::TextDisabled(paths.size() > TERRAIN_SCATTER_PALETTE_LIMIT ? "Select up to 16 assets."
            : paths.size() > 1 ? "Equal mix   |   One brush" : "Ctrl+click to mix assets");
    }
    if (!m_terrainPaintStatus.empty()) {
        ImGui::TextWrapped("%s", m_terrainPaintStatus.c_str());
    }
}

bool AssetBrowserPanel::PassesTypeFilter(const Entry& e) const
{
    // サブアセットは親が表示されていれば常に表示
    if (e.isSubAsset) {
        return true;
    }
    if (m_typeFilterMask == 0 || e.isDir) {
        return true;
    }

    // 有効なフィルタのいずれかに当てはまれば表示する (OR 結合): 1 つのファイルが 2 つの種別に
    // 同時に属することはないため、AND にすると 2 個目を有効にした瞬間に必ず 0 件になる。
    for (int type = 1; type < static_cast<int>(TypeFilter::COUNT); ++type) {
        if ((m_typeFilterMask & (1u << type)) == 0) {
            continue;
        }
        if (MatchesTypeFilter(e, static_cast<TypeFilter>(type))) {
            return true;
        }
    }
    return false;
}

bool AssetBrowserPanel::MatchesTypeFilter(const Entry& e, TypeFilter type)
{
    if (type == TypeFilter::InstanceSet) {
        return e.isInstanceSet && !NormalizeAssetPath(e.path).starts_with("Assets/Terrain/Scatter/Painted/");
    }
    const asset::AssetKind entryKind = asset::ClassifyAssetExtension(e.ext);
    const std::span<const asset::AssetKind> kinds = KindsOfTypeFilter(type);
    if (kinds.empty()) {
        return true;
    }
    return std::find(kinds.begin(), kinds.end(), entryKind) != kinds.end();
}

void AssetBrowserPanel::InvalidateListCache()
{
    m_listCacheDirty = true;
    m_listMetadata.clear();
}

const AssetBrowserPanel::ListMetadata& AssetBrowserPanel::ListMetadataFor(const Entry& entry)
{
    const auto [it, inserted] = m_listMetadata.try_emplace(entry.path);
    if (!inserted) {
        return it->second;
    }
    auto& metadata = it->second;
    const auto path = util::FileSystem::PathFromUtf8(entry.path);
    std::error_code error;
    if (!entry.isDir) {
        metadata.size = std::filesystem::file_size(path, error);
        metadata.sizeAvailable = !error;
        if (error) {
            metadata.size = 0;
        }
    }
    const auto modified = std::filesystem::last_write_time(path, error);
    if (!error) {
        metadata.modified = static_cast<long long>(modified.time_since_epoch().count());
        const auto systemTime = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            modified - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
        const std::time_t time = std::chrono::system_clock::to_time_t(systemTime);
        char label[32]{};
        if (const auto* local = std::localtime(&time)) {
            std::strftime(label, sizeof(label), "%Y-%m-%d %H:%M", local);
        }
        metadata.modifiedLabel = label;
    }
    return metadata;
}

void AssetBrowserPanel::DrawListView(EditorContext& ctx, const std::string& filter)
{
    FBZZ_PROFILE_SCOPE("AssetBrowser::ListView");
    const bool globalSearch = IsGlobalSearchActive();
    const std::vector<Entry>& entries = VisibleEntries();

    constexpr ImGuiTableFlags kTableFlags =
        ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable |
        ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable;
    if (!ImGui::BeginTable("##list", 4, kTableFlags)) {
        return;
    }

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name",     ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort);
    ImGui::TableSetupColumn("Type",     ImGuiTableColumnFlags_WidthFixed, 70.0f);
    ImGui::TableSetupColumn("Size",     ImGuiTableColumnFlags_WidthFixed, 62.0f);
    ImGui::TableSetupColumn("Modified", ImGuiTableColumnFlags_WidthFixed, 116.0f);
    ImGui::TableHeadersRow();

    auto* specs = ImGui::TableGetSortSpecs();
    const int col = specs && specs->SpecsCount > 0 ? specs->Specs[0].ColumnIndex : -1;
    const bool asc = !specs || specs->SpecsCount == 0
        || specs->Specs[0].SortDirection != ImGuiSortDirection_Descending;
    const bool rebuild = m_listCacheDirty || m_listFilter != filter
        || m_listTypeFilter != m_typeFilterMask || m_listGlobalSearch != globalSearch
        || m_listSortColumn != col || m_listSortAscending != asc || (specs && specs->SpecsDirty);
    if (rebuild) {
        m_listIndices.clear();
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            // 横断検索は索引のスコア順と部分列一致を維持する。
            if (!globalSearch && ((!filter.empty() && !util::StringUtils::ContainsCI(entry.name, filter))
                || !PassesTypeFilter(entry))) {
                continue;
            }
            m_listIndices.push_back(i);
        }
    }
    if (rebuild && !globalSearch && col >= 0) {
        // 大文字小文字を無視した比較 (プラットフォーム拡張に依存しない)。
        auto ciCmp = [](const std::string& a, const std::string& b) -> int {
            const size_t n = std::min(a.size(), b.size());
            for (size_t i = 0; i < n; ++i) {
                const int ca = std::tolower(static_cast<unsigned char>(a[i]));
                const int cb = std::tolower(static_cast<unsigned char>(b[i]));
                if (ca != cb) return ca < cb ? -1 : 1;
            }
            return (a.size() == b.size()) ? 0 : (a.size() < b.size() ? -1 : 1);
        };

        std::stable_sort(m_listIndices.begin(), m_listIndices.end(), [&](size_t a, size_t b) {
            const Entry& ea = entries[a];
            const Entry& eb = entries[b];
            // フォルダ先頭固定 (昇降に関わらず)
            if (ea.isDir != eb.isDir) {
                return ea.isDir;
            }
            int cmp = 0;
            switch (col) {
            case 1:  cmp = ciCmp(ea.ext, eb.ext); break;
            case 2:  { const auto sa = ListMetadataFor(ea).size, sb = ListMetadataFor(eb).size;
                       cmp = (sa < sb) ? -1 : (sa > sb) ? 1 : 0; } break;
            case 3:  { const auto ta = ListMetadataFor(ea).modified, tb = ListMetadataFor(eb).modified;
                       cmp = (ta < tb) ? -1 : (ta > tb) ? 1 : 0; } break;
            default: cmp = ciCmp(ea.name, eb.name); break;
            }
            if (cmp == 0) {
                cmp = ciCmp(ea.name, eb.name);
            }
            return asc ? (cmp < 0) : (cmp > 0);
        });
    }
    m_listCacheDirty = false;
    m_listFilter = filter;
    m_listTypeFilter = m_typeFilterMask;
    m_listGlobalSearch = globalSearch;
    m_listSortColumn = col;
    m_listSortAscending = asc;
    if (specs) {
        specs->SpecsDirty = false;
    }
    const auto& visIndices = m_listIndices;
    if (visIndices.empty() && (!filter.empty() || m_typeFilterMask)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextWrapped("%s", LOCT("No matching assets"));
    }

    // Reveal 要求の対象行。間引かれていても必ず描かせてからスクロールを合わせる: ImGuiListClipper は
    // 表示範囲外の行を一切描かないため、IncludeItemByIndex で対象行だけ描画対象へ戻さないと
    // SetScrollHereY を呼ぶ機会が来ない。
    int scrollToRow = -1;
    if (!m_scrollToPath.empty()) {
        for (size_t visible = 0; visible < visIndices.size(); ++visible) {
            if (entries[visIndices[visible]].path != m_scrollToPath) {
                continue;
            }
            scrollToRow = static_cast<int>(visible);
            break;
        }
        m_scrollToPath.clear();
    }

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(visIndices.size()));
    if (scrollToRow >= 0) {
        clipper.IncludeItemByIndex(scrollToRow);
    }
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const Entry& e = entries[visIndices[i]];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            if (i == scrollToRow) {
                ImGui::SetScrollHereY(0.5f);
            }

            // 主選択 (Inspector に出ている 1 件) もハイライト対象にする: グリッドでは主選択が強調されるのに、
            // リストでは Ctrl 選択したものしか光らず「選んだはずの行が光らない」状態だった。
            const bool primarySelected = !e.isDir && e.path == ctx.selectedAssetPath;
            const bool selected = primarySelected || m_selectedPaths.contains(e.path);
            const bool emphasized = primarySelected || m_selectedPaths.size() <= 1;
            const bool panelFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
            if (selected)
                ImGui::PushStyleColor(ImGuiCol_Header,
                                      ImGui::ColorConvertU32ToFloat4(
                                          ui::TileSelectionFill(emphasized, panelFocused)));
            if (ImGui::Selectable("##row", selected,
                    ImGuiSelectableFlags_SpanAllColumns |
                    ImGuiSelectableFlags_AllowOverlap, { 0.0f, 0.0f })) {
                HandleEntryClick(e, ctx, true);
            }
            if (selected) {
                ImGui::PopStyleColor();
            }
            const bool hov = ImGui::IsItemHovered();
            // HandleEntryClick は Selectable が離された行でしか呼ばれず、押下フレームの
            // リセットを通らない。ここで戻さないと一度ドラッグした後のクリック選択が全部捨てられる。
            if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                m_entryDragStarted    = false;
                m_doubleClickConsumed = false;
            }
            // グリッドと同じ ASSET_PATH を発行し、List 表示でもファイル / フォルダを整理できるようにする。
            if (!e.isMount && !e.isPackageAsset && ImGui::BeginDragDropSource()) {
                m_entryDragStarted = true;
                PublishAssetDrag(e, ctx);
                ImGui::EndDragDropSource();
            }
            if (e.isDir && ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
                    std::string sourcePath;
                    if (ReadAssetDragPayload(p, sourcePath)) {
                        QueueAssetMove(sourcePath, e.path);
                    }
                }
                ImGui::EndDragDropTarget();
            }
            // 色を付けたフォルダだけ、行の左端にその色のバーを立てる。
            // グリッドのカードと同じ手がかりを List にも通す。
            // 主選択のアクセントバーはこの上に重ねて描かれ、そちらが優先される。
            if (ImVec4 folderColor; e.isDir && TryGetFolderColor(ctx, e.path, folderColor)) {
                ImDrawList* rowDl = ImGui::GetWindowDrawList();
                const ImVec2 rowMin = ImGui::GetItemRectMin();
                const ImVec2 rowMax = ImGui::GetItemRectMax();
                rowDl->AddRectFilled({ rowMin.x, rowMin.y + 1.0f },
                                     { rowMin.x + 3.0f, rowMax.y - 1.0f },
                                     ImGui::ColorConvertFloat4ToU32(folderColor));
            }
            // 主選択の行だけ左端にアクセントバーを立て、複数選択の中の「現在の対象」を示す。
            if (selected && emphasized) {
                ui::DrawSelectionAccent(ImGui::GetWindowDrawList(),
                                        ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                        true, true, 2.0f);
            }
            // エクスプローラーからのドロップがこのフォルダ行に落ちたら取り込み先にする。
            if (e.isDir) {
                ConsiderExternalDropTarget(e.path, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            }
            if (hov && ImGui::IsMouseDoubleClicked(0)) {
                HandleEntryDoubleClick(e, ctx, true);
            }
            DrawEntryContextMenu(e, ctx);

            ImGui::SameLine();
            // サブアセットは親の下にぶら下がる形で字下げし、罫線で従属関係を示す。
            if (e.isSubAsset) {
                ImGui::Dummy({ 14.0f, 0.0f });
                ImGui::SameLine(0.0f, 0.0f);
                // └
                ImGui::TextDisabled("\xe2\x94\x94");
                ImGui::SameLine();
            }
            const ImVec4 col = ResolveEntryColor(e, ctx);
            ImVec4 folderTint;
            const bool tintedFolder = e.isDir && TryGetFolderColor(ctx, e.path, folderTint);
            if (DrawOriginalTypeIcon(ImGui::GetCursorScreenPos(), ImGui::GetTextLineHeight(), e,
                                     tintedFolder ? &folderTint : nullptr)) {
                ImGui::Dummy({ ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight() });
            } else {
                ImGui::TextColored(col, "%s", e.isDir ? "[D]" : EntryLabel(e));
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(e.name.c_str());

            // 横断検索中は所在フォルダを併記する: 名前だけでは同名アセットを区別できず、
            // 「どこの Player.mat か」が分からない。
            if (globalSearch) {
                ImGui::SameLine();
                const std::string folder = AssetDirectory(e.path);
                std::string relative = folder;
                if (util::FileSystem::IsChildPathText(folder, m_rootPath)) {
                    relative = folder.size() > m_rootPath.size()
                        ? "Assets/" + folder.substr(m_rootPath.size() + 1)
                        : "Assets";
                }
                ImGui::TextDisabled("- %s", relative.c_str());
            }

            ImGui::TableSetColumnIndex(1);
            ImGui::TextDisabled("%s", e.isDir ? "Folder" : e.ext.c_str());

            ImGui::TableSetColumnIndex(2);
            if (!e.isDir) {
                const auto& metadata = ListMetadataFor(e);
                const auto fsz = metadata.size;
                if (metadata.sizeAvailable) {
                    if (fsz < 1024) {
                        ImGui::TextDisabled("%zu B", fsz);
                    } else if (fsz < (1 << 20)) {
                        ImGui::TextDisabled("%.1f KB", fsz / 1024.0);
                    } else {
                        ImGui::TextDisabled("%.1f MB", fsz / (1024.0 * 1024.0));
                    }
                }
            }

            ImGui::TableSetColumnIndex(3);
            {
                const auto& metadata = ListMetadataFor(e);
                if (!metadata.modifiedLabel.empty()) {
                    ImGui::TextDisabled("%s", metadata.modifiedLabel.c_str());
                }
            }

            ImGui::PopID();
        }
    }
    clipper.End();
    ImGui::EndTable();
}

void AssetBrowserPanel::DrawSaveModifiedDialog()
{
    if (m_showSaveModifiedDialog) {
        ImGui::OpenPopup("##save_modified_dlg");
        m_showSaveModifiedDialog = false;
        m_saveModifiedExcluded.clear();
        m_saveModifiedFailures = 0;
    }

    const auto& dirty = AssetDirtyRegistry::GetAll();
    const auto viewSize = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize({ std::min(480.0f, viewSize.x * 0.9f), 0.0f }, ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints({ 0.0f, 0.0f }, { viewSize.x * 0.9f, viewSize.y * 0.9f });
    if (ImGui::BeginPopupModal("##save_modified_dlg", nullptr,
                               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize))
    {
        const int count = static_cast<int>(dirty.size());
        ImGui::TextUnformatted("Unsaved Assets");
        ImGui::SameLine();
        ImGui::TextDisabled("(%d)", count);
        ImGui::Separator();

        std::vector<std::string> selectedPaths;
        for (const auto& item : dirty) {
            ImGui::PushID(item.path.c_str());
            bool sel = std::find(m_saveModifiedExcluded.begin(), m_saveModifiedExcluded.end(), item.path)
                == m_saveModifiedExcluded.end();
            if (ImGui::Checkbox("##chk", &sel)) {
                if (sel) {
                    std::erase(m_saveModifiedExcluded, item.path);
                } else {
                    m_saveModifiedExcluded.push_back(item.path);
                }
            }
            if (sel) {
                selectedPaths.push_back(item.path);
            }
            ImGui::SameLine();
            ImGui::TextColored({ 1.0f, 0.75f, 0.2f, 1.0f }, "[%s]", item.typeLabel.c_str());
            ImGui::SameLine();
            ImGui::TextWrapped("%s", item.displayPath.c_str());
            ImGui::PopID();
        }

        if (m_saveModifiedFailures > 0) {
            ImGui::TextWrapped("Could not save %d asset(s). The edits are still pending.", m_saveModifiedFailures);
        }
        ImGui::Separator();
        ImGui::BeginDisabled(selectedPaths.empty());
        if (ImGui::Button("Save Selected")) {
            m_saveModifiedFailures = 0;
            for (const auto& path : selectedPaths) {
                if (AssetDirtyRegistry::IsDirty(path) && !AssetDirtyRegistry::Save(path)) {
                    ++m_saveModifiedFailures;
                }
            }
            if (m_saveModifiedFailures == 0) {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Save All")) {
            m_saveModifiedFailures = AssetDirtyRegistry::SaveAll();
            if (m_saveModifiedFailures == 0 && !AssetDirtyRegistry::HasAny()) {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard All")) {
            AssetDirtyRegistry::DiscardAll();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }
}

} // namespace fbzz::editor
