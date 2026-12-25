/// @file    ImGuiWidgets_AssetPicker.cpp
/// @brief   アセットピッカーのモーダル (一覧・検索・スプライト選択) の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ImGuiWidgetsInternal.hpp"

#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::editor::widgets {

using namespace internal;

void OpenAssetPicker(std::string& target, const char* filterExts,
                     const std::string& projectRoot, ImVec2 anchorPos)
{
    auto& ws = State();
    ws.picker.open        = true;
    ws.picker.host        = AssetPickerHost::INSPECTOR;
    ws.picker.target      = &target;
    ws.picker.fieldId = 0;
    ws.picker.fieldPicked = false;
    ws.picker.justPickedTarget = nullptr;
    ws.picker.projectRoot = projectRoot;
    ws.picker.filterExts  = SplitFilterExts(filterExts);
    ws.picker.search[0]   = '\0';
    ws.picker.anchorPos   = anchorPos;
    AssetSearch::SetProjectRoot(projectRoot);
}

void DrawAssetPickerModal(renderer::ResourceManager* resources,
                           renderer::IImGuiRenderer* imgui,
                           AssetPickerHost host)
{
    auto& ws = State();
    if (ws.picker.host != host) {
        return;
    }
    ws.thumbnailResources = resources;
    ws.thumbnailImGui = imgui;
    if (ws.picker.fieldId != 0 && ImGui::GetFrameCount() - ws.picker.fieldSeenFrame > 1) {
        ws.picker.fieldId = 0;
        ws.picker.fieldPicked = false;
        ws.picker.open = false;
        if (ImGui::BeginPopup("##asset_picker")) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        return;
    }
    if (ws.picker.open) {
        ImGui::OpenPopup("##asset_picker");
        ws.picker.open = false;
        // 開くたびにサムネイルを作り直し、直近のアセット編集を反映する。
        ws.thumbCache.clear();
        ws.spriteCache.clear();
    }

    // パネル位置: フィールド左端の直下。画面端でクランプ
    // Texture の絵と名前を同時に判別できるよう、Inspector 幅より少し広い
    // オブジェクトピッカーとして表示する。
    constexpr float kW = 460.0f;
    constexpr float kH = 480.0f;
    const ImVec2 vpPos  = ImGui::GetWindowViewport()->Pos;
    const ImVec2 vpSize = ImGui::GetWindowViewport()->Size;
    const float windowW = std::max(280.0f, std::min(kW, vpSize.x - 8.0f));
    const float windowH = std::max(240.0f, std::min(kH, vpSize.y - 8.0f));
    ImVec2 pos = ws.picker.anchorPos;
    pos.x = std::max(pos.x, vpPos.x + 4.0f);
    if (pos.x + windowW > vpPos.x + vpSize.x - 4.0f) {
        pos.x = vpPos.x + vpSize.x - windowW - 4.0f;
    }
    if (pos.y + windowH > vpPos.y + vpSize.y - 4.0f) {
        pos.y = ws.picker.anchorPos.y - windowH - ImGui::GetFrameHeightWithSpacing();
    }
    pos.y = std::max(pos.y, vpPos.y + 4.0f);

    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize({ windowW, windowH }, ImGuiCond_Always);
    if (!ImGui::BeginPopup("##asset_picker",
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar)) {
        return;
    }

    // 検索バー
    const ImGuiStyle& style = ImGui::GetStyle();
    const float refreshW = ImGui::CalcTextSize(LOCT("Reindex")).x + style.FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - refreshW - style.ItemSpacing.x);
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    // EnterReturnsTrue: 入力自体は毎フレーム反映されたまま、戻り値だけが
    // 「Enter が押された」を表すようになる。1 件に絞れたらそのまま確定できる。
    const bool enterPressed = ImGui::InputTextWithHint(
        "##search", LOCT("Search by name..."), ws.picker.search, sizeof(ws.picker.search),
        ImGuiInputTextFlags_EnterReturnsTrue);

    ImGui::SameLine();
    if (ImGui::Button(LOC("Reindex"), { refreshW, 0.0f })) {
        AssetSearch::Rebuild();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", LOCT("Rebuild the asset index\n(use this if a new file does not show up)"));
    }

    const std::string searchStr = ws.picker.search;

    // 索引をスコア順 (完全一致 > 前方一致 > 部分一致 > 部分列一致) で引く。
    // 全件取り出して描画時に Match で捨てるとパス順のまま並び、部分列一致まで拾う都合で
    // 無関係なファイルが大量に混ざる。
    constexpr std::size_t kMaxPickerRows = 300;
    const auto candidates =
        AssetSearch::Query(searchStr, ws.picker.filterExts, kMaxPickerRows);

    // 絞り込み条件と件数を 1 行で見せる。索引が空なのか語が悪いのかを区別できるようにする。
    {
        std::string status;
        for (const std::string& ext : ws.picker.filterExts) {
            if (!status.empty()) {
                status += " ";
            }
            status += ext;
        }
        if (status.empty()) {
            status = "all files";
        }
        char countBuf[64];
        std::snprintf(countBuf, sizeof(countBuf), "  -  %zu / %zu indexed",
                      candidates.size(), AssetSearch::Count());
        status += countBuf;
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextFaint));
        ImGui::TextUnformatted(status.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    // アセットリスト
    ImGui::BeginChild("##list", { 0.0f, ImGui::GetContentRegionAvail().y }, false);

    // 最初の候補。検索欄で Enter を押したときの決定先にする。
    const std::string* firstReference = nullptr;
    std::string firstReferenceStorage;

    // "(none)" — フィールドをクリアするオプション
    {
        const std::string* current = AssetPickerValue();
        const bool selNone = current != nullptr && current->empty();
        if (ImGui::Selectable(LOC("(none)"), selNone)) {
            CompleteAssetPick({});
            ImGui::CloseCurrentPopup();
        }
        ImGui::Separator();
    }

    // 行の寸法もフォントサイズから作る: 62px 固定だと UI スケールを上げたとき 2 行ぶんのテキストが行に収まらず、下段のパスが次の行のサムネイルへ重なる。
    const float rowPad = std::floor(std::max(4.0f, ImGui::GetFontSize() * 0.42f));
    const float lineH  = ImGui::GetTextLineHeight();
    const float gapY   = std::floor(rowPad * 0.8f);
    const float rowH   = std::floor(std::max(ImGui::GetFontSize() * 4.0f,
                                             lineH * 2.0f + gapY + rowPad * 2.0f));
    // 選択行の左バーは、コンポーネントカードの帯と同じ太さにそろえる。
    const float selectionBar = Metrics().accent;

    auto drawEntry = [&](const std::string& absPath, const std::string& ext,
                         const std::string& displayName, const std::string& reference,
                         const asset::SpriteRect* sprite) {
        if (firstReferenceStorage.empty()) {
            firstReferenceStorage = reference;
            firstReference = &firstReferenceStorage;
        }

        const std::string* current = AssetPickerValue();
        const bool selected = current != nullptr && *current == reference;
        ImGui::PushID(reference.c_str());
        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
        const float rowW = ImGui::GetContentRegionAvail().x;

        // 行の地色。選択はアクセント、ホバーは Surface。
        // 当たり判定用の Selectable は最後に置くため、ホバーは前フレームの矩形で自前に見る。
        const ImVec2 mouse = ImGui::GetMousePos();
        const bool rowHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)
                             && mouse.x >= rowMin.x && mouse.x < rowMin.x + rowW
                             && mouse.y >= rowMin.y && mouse.y < rowMin.y + rowH;
        if (selected || rowHovered) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                rowMin, { rowMin.x + rowW, rowMin.y + rowH },
                EditorTheme::ColorU32(selected ? ThemeColor::AccentSoft : ThemeColor::SurfaceHover,
                                      selected ? 0.85f : 0.6f),
                4.0f);
        }
        if (selected) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                rowMin, { rowMin.x + selectionBar, rowMin.y + rowH },
                EditorTheme::ColorU32(ThemeColor::Accent), ImGui::GetStyle().FrameRounding,
                ImDrawFlags_RoundCornersLeft);
        }

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const float thumbSize = rowH - rowPad * 2.0f;
        const ImVec2 thumbMin = { rowMin.x + rowPad * 2.0f, rowMin.y + rowPad };
        const ImVec2 thumbMax = { thumbMin.x + thumbSize, thumbMin.y + thumbSize };
        const ImVec4 badgeColor = ExtBadgeColor(ext);
        const std::string textureReference = NormalizeAssetPath(absPath);
        const PickerThumb& thumb =
            ResolveThumb(absPath, textureReference, ext, resources, imgui);

        ImVec2 uvMin = { 0.0f, 0.0f };
        ImVec2 uvMax = { 1.0f, 1.0f };
        if (sprite != nullptr && thumb.width > 0 && thumb.height > 0) {
            const float width = static_cast<float>(thumb.width);
            const float height = static_cast<float>(thumb.height);
            const float spriteWidth = sprite->width > 0
                ? static_cast<float>(sprite->width) : width;
            const float spriteHeight = sprite->height > 0
                ? static_cast<float>(sprite->height) : height;
            uvMin = {
                static_cast<float>(sprite->x) / width,
                static_cast<float>(sprite->y) / height
            };
            uvMax = {
                (static_cast<float>(sprite->x) + spriteWidth) / width,
                (static_cast<float>(sprite->y) + spriteHeight) / height
            };
        }

        if (thumb.texId) {
            constexpr int CHECKER_COUNT = 6;
            const float checkerSize = thumbSize / static_cast<float>(CHECKER_COUNT);
            for (int y = 0; y < CHECKER_COUNT; ++y) {
                for (int x = 0; x < CHECKER_COUNT; ++x) {
                    const ImU32 color = ((x + y) & 1) == 0
                        ? IM_COL32(70, 70, 70, 255)
                        : IM_COL32(42, 42, 42, 255);
                    const ImVec2 checkerMin = {
                        thumbMin.x + checkerSize * static_cast<float>(x),
                        thumbMin.y + checkerSize * static_cast<float>(y)
                    };
                    const ImVec2 checkerMax = {
                        std::min(checkerMin.x + checkerSize, thumbMax.x),
                        std::min(checkerMin.y + checkerSize, thumbMax.y)
                    };
                    drawList->AddRectFilled(checkerMin, checkerMax, color);
                }
            }
            drawList->AddImageRounded(ToImTextureID(thumb.texId),
                                      thumbMin, thumbMax, uvMin, uvMax,
                                      IM_COL32_WHITE, 3.0f);
        } else if (thumb.color.w > 0.0f) {
            drawList->AddRectFilled(
                thumbMin, thumbMax, ImGui::GetColorU32(thumb.color), 3.0f);
        } else {
            const ImU32 fill = ImGui::GetColorU32(
                { badgeColor.x, badgeColor.y, badgeColor.z, 0.28f });
            drawList->AddRectFilled(thumbMin, thumbMax, fill, 3.0f);
            drawList->AddRect(
                thumbMin, thumbMax, ImGui::GetColorU32(badgeColor), 3.0f);
        }
        drawList->AddRect(thumbMin, thumbMax, IM_COL32(0, 0, 0, 90), 3.0f);

        const float textLeft = thumbMax.x + rowPad * 1.6f;
        std::string badge = sprite != nullptr
            ? "SPRITE" : (ext.size() > 1 ? ext.substr(1) : ext);
        for (char& c : badge) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }

        // 名前 + パスの 2 行を行の中央へ置く。
        const float blockH = lineH * 2.0f + gapY;
        const float nameY  = rowMin.y + std::floor((rowH - blockH) * 0.5f);

        // 拡張子は角丸のピルにする。"[MAT]" の文字より小さく収まり、色の面積が増えて
        // 種別をスクロール中の視野で拾いやすい。
        float nameRight = rowMin.x + rowW - rowPad * 2.0f;
        if (!badge.empty()) {
            const ImVec2 badgeSize = ImGui::CalcTextSize(badge.c_str());
            const float  pillPadY  = std::floor(gapY * 0.5f);
            const ImVec2 pillMax = { nameRight, nameY + badgeSize.y + pillPadY };
            const ImVec2 pillMin = { pillMax.x - badgeSize.x - gapY * 2.0f, nameY - pillPadY };
            drawList->AddRectFilled(pillMin, pillMax,
                ImGui::GetColorU32({ badgeColor.x, badgeColor.y, badgeColor.z, 0.22f }),
                (pillMax.y - pillMin.y) * 0.5f);
            drawList->AddText({ pillMin.x + gapY, nameY },
                              ImGui::GetColorU32(badgeColor), badge.c_str());
            nameRight = pillMin.x - rowPad * 1.6f;
        }

        // 名前は右のピルへ食い込まないよう末尾を省略する。
        {
            const float availW = std::max(ImGui::GetFontSize(), nameRight - textLeft);
            const char* nameEnd = displayName.c_str() + displayName.size();
            drawList->PushClipRect({ textLeft, rowMin.y },
                                   { textLeft + availW, rowMin.y + rowH }, true);
            drawList->AddText({ textLeft, nameY },
                              EditorTheme::ColorU32(ThemeColor::Text),
                              displayName.c_str(), nameEnd);
            drawList->PopClipRect();
        }

        // 参照パスは末尾 (ファイル名側) が読めるよう、あふれたら先頭を省略する。
        {
            const float availW = std::max(ImGui::GetFontSize(),
                                          rowMin.x + rowW - rowPad * 2.0f - textLeft);
            const std::string shown = ElideLeadingToWidth(reference, availW);
            drawList->AddText({ textLeft, nameY + lineH + gapY },
                              EditorTheme::ColorU32(ThemeColor::TextFaint), shown.c_str());
        }

        ImGui::SetCursorScreenPos(rowMin);
        if (ImGui::Selectable("##row", selected,
                ImGuiSelectableFlags_AllowOverlap, { rowW, rowH })) {
            CompleteAssetPick(reference);
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            if (thumb.texId) {
                ImGui::Image(ToImTextureID(thumb.texId), { 160.0f, 160.0f }, uvMin, uvMax);
                ImGui::Separator();
            }
            ImGui::TextUnformatted(displayName.c_str());
            ImGui::TextDisabled("%s", reference.c_str());
            ImGui::EndTooltip();
        }
        ImGui::PopID();
        ImGui::Dummy({ 0.0f, 2.0f });
    };

    for (const AssetSearchHit& candidate : candidates) {
        const std::string& absPath  = candidate.entry->absolutePath;
        const std::string& ext      = candidate.entry->extension;
        const std::string& filename = candidate.entry->filename;
        const std::string textureReference = NormalizeAssetPath(absPath);
        drawEntry(absPath, ext, filename, textureReference, nullptr);

        // 切り抜きを読めない欄にコマを並べない。並べると «選べたのに効かない» になる。
        if (!asset::IsImageSourceKind(asset::ClassifyAssetExtension(ext)) || !AllowsSprites(ws.picker.filterExts)) {
            continue;
        }

        // スプライトのサブ項目。親テクスチャ名が語に当たっているなら全部出し、
        // パス経由でしか当たっていないならスプライト名でも絞る。
        // アトラス 1 枚に 40 個入っていることがあり、一覧が親 1 枚で埋まる。
        const bool parentMatched =
            searchStr.empty() || AssetSearch::Match(filename, searchStr) != 0;
        for (const asset::SpriteRect& sprite : ResolveSprites(absPath)) {
            if (!parentMatched && AssetSearch::Match(sprite.name, searchStr) == 0) {
                continue;
            }
            drawEntry(absPath, ext, sprite.name,
                      asset::MakeSpriteReference(
                          textureReference, sprite.id.empty() ? sprite.name : sprite.id),
                      &sprite);
        }
    }

    // 空の結果は「何も出ない」ではなく理由を出す: 索引が空 (プロジェクトルート未設定) なのか語が当たっていないのかで次にやることが違い、区別が付かないと「検索が壊れている」ようにしか見えない。
    if (firstReference == nullptr) {
        ImGui::Spacing();
        if (AssetSearch::Count() == 0) {
            ImGui::TextDisabled("%s", LOCT("The asset index is empty."));
            ImGui::TextDisabled("%s", LOCT("Press R above to rebuild it."));
        } else if (!searchStr.empty()) {
            ImGui::TextDisabled(LOCT("No asset matches \"%s\"."), searchStr.c_str());
        } else {
            ImGui::TextDisabled("%s", LOCT("No asset of this type was found in the project."));
        }
    }

    // 検索欄で Enter → 先頭の候補を決定する。1 件に絞れたときに
    // マウスへ手を戻さず確定できるようにする。
    if (firstReference != nullptr && enterPressed) {
        CompleteAssetPick(*firstReference);
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndChild();
    ImGui::EndPopup();
}

} // namespace fbzz::editor::widgets
