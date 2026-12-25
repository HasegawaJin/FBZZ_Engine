/// @file    ImGuiWidgets_Layout.cpp
/// @brief   プロパティ行・省略表示・リスト行ツールバー・参照スロットのレイアウト部品。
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

namespace {

/// @brief ◎ (一覧から選ぶ) と × (クリア) のグリフを描く。
/// @param[in,out] drawList 描画先。
/// @param[in] center 中心のスクリーン座標。
/// @param[in] size グリフの大きさ [px]。
/// @param[in] color 線の色。
/// @note ◎ (一覧から選ぶ) と × (クリア) のグリフ。フォントが ASCII 中心なので、
/// @note 文字を代用すると行ごとに太さと中心がばらついてアイコンとして読めない。
void DrawPickGlyph(ImDrawList* drawList, ImVec2 center, float size, ImU32 color)
{
    drawList->AddCircle(center, size * 0.30f, color, 16,
                        (std::max)(1.0f, size * 0.085f));
    drawList->AddCircleFilled(center, size * 0.11f, color, 12);
}

void DrawClearGlyph(ImDrawList* drawList, ImVec2 center, float size, ImU32 color)
{
    const float reach     = size * 0.22f;
    const float thickness = (std::max)(1.0f, size * 0.10f);
    drawList->AddLine(ImVec2{ center.x - reach, center.y - reach },
                      ImVec2{ center.x + reach, center.y + reach }, color, thickness);
    drawList->AddLine(ImVec2{ center.x - reach, center.y + reach },
                      ImVec2{ center.x + reach, center.y - reach }, color, thickness);
}

/// @brief ▲ / ▼ (1 つ上へ / 1 つ下へ) のグリフを描く。
/// @param[in,out] drawList 描画先。
/// @param[in] center 中心のスクリーン座標。
/// @param[in] size グリフの大きさ [px]。
/// @param[in] color 線の色。
/// @param[in] up true なら上向き、false なら下向き。
/// @note ▲ / ▼ (1 つ上へ / 1 つ下へ)。三角の塗りではなく山形の 2 本線にする。
/// @note 塗り三角は小さい寸法だとアンチエイリアスで潰れて「点」に見えるが、線なら太さを font size に比例させられ UI スケールを変えても形が残る。
void DrawChevronGlyph(ImDrawList* drawList, ImVec2 center, float size, ImU32 color, bool up)
{
    const float halfW     = size * 0.20f;
    const float halfH     = size * 0.10f;
    const float thickness = (std::max)(1.0f, size * 0.10f);
    const float dir       = up ? -1.0f : 1.0f;
    const ImVec2 apex{ center.x, center.y + halfH * dir };
    drawList->AddLine(ImVec2{ center.x - halfW, center.y - halfH * dir }, apex, color, thickness);
    drawList->AddLine(ImVec2{ center.x + halfW, center.y - halfH * dir }, apex, color, thickness);
}

/// @brief + (要素を足す) のグリフを描く。
/// @param[in,out] drawList 描画先。
/// @param[in] center 中心のスクリーン座標。
/// @param[in] size グリフの大きさ [px]。
/// @param[in] color 線の色。
/// @note + (要素を足す)。
void DrawPlusGlyph(ImDrawList* drawList, ImVec2 center, float size, ImU32 color)
{
    const float reach     = size * 0.24f;
    const float thickness = (std::max)(1.0f, size * 0.10f);
    drawList->AddLine(ImVec2{ center.x - reach, center.y },
                      ImVec2{ center.x + reach, center.y }, color, thickness);
    drawList->AddLine(ImVec2{ center.x, center.y - reach },
                      ImVec2{ center.x, center.y + reach }, color, thickness);
}

/// @brief ⠿ (ドラッグつまみ) のグリフを描く。
/// @param[in,out] drawList 描画先。
/// @param[in] center 中心のスクリーン座標。
/// @param[in] size グリフの大きさ [px]。
/// @param[in] color 点の色。
/// @note ⠿ (ドラッグつまみ)。2 列 3 段の点で「掴んで動かせる」ことを示す慣用表現。
void DrawGripGlyph(ImDrawList* drawList, ImVec2 center, float size, ImU32 color)
{
    const float stepY  = (std::max)(2.0f, size * 0.17f);
    const float stepX  = (std::max)(2.0f, size * 0.13f);
    const float radius = (std::max)(1.0f, size * 0.055f);
    for (int row = -1; row <= 1; ++row)
        for (int col = -1; col <= 1; col += 2)
            drawList->AddCircleFilled(
                { center.x + stepX * static_cast<float>(col),
                  center.y + stepY * static_cast<float>(row) },
                radius, color, 6);
}

/// @note リスト行の小さなグリフボタン共通処理。
/// @note 参照スロットの ◎ / × と同じく「透明ボタン + 自前グリフ + ホバーで明色化」で組む。
enum class ListGlyph { Up, Down, Remove, Add, Grip };

bool ListGlyphButton(const char* id, ListGlyph glyph, bool enabled, const char* tooltip)
{
    const float size = ImGui::GetFrameHeight();
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    const bool pressed = ImGui::Button(id, { size, size });
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);

    const ImVec2 center{ (ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                         (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f };
    // 無効なボタンは沈めた色にして、押せる / 押せないを色で先に伝える。
    const ImU32 color = EditorTheme::ColorU32(
        !enabled ? ThemeColor::TextFaint : (hovered ? ThemeColor::Text : ThemeColor::TextMuted));

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    switch (glyph) {
    case ListGlyph::Up:
        DrawChevronGlyph(drawList, center, size, color, true);
        break;
    case ListGlyph::Down:
        DrawChevronGlyph(drawList, center, size, color, false);
        break;
    case ListGlyph::Remove:
        DrawClearGlyph(drawList, center, size, color);
        break;
    case ListGlyph::Add:
        DrawPlusGlyph(drawList, center, size, color);
        break;
    case ListGlyph::Grip:
        DrawGripGlyph(drawList, center, size, color);
        break;
    }
    ImGui::EndDisabled();

    if (hovered && tooltip && tooltip[0]) {
        ImGui::SetTooltip("%s", LOCT(tooltip));
    }
    return pressed && enabled;
}

/// @note 並び替えペイロード。listId を載せることで、同時に開いている別のリストへは落とせない。
/// @note 文字列 scope ではなく ID にする: 配列フィールドは名前が同じでも別 Script / 別要素にいくらでも生え一意な名前を人が付けられないため、ImGui の ID 木をそのまま使う。
struct ListReorderPayload {
    ImGuiID listId = 0; ///< 並び替え中のリストの ImGui ID。
    int     index  = -1; ///< 移動元の要素番号。
};

} // namespace

std::string ElideToWidth(const char* text, float maxWidth, const char* ellipsis)
{
    if (!text || maxWidth <= 0.0f) {
        return {};
    }
    if (ImGui::CalcTextSize(text).x <= maxWidth) {
        return text;
    }

    const float       ellipsisW = ImGui::CalcTextSize(ellipsis).x;
    if (ellipsisW > maxWidth) {
        return {};
    }
    const std::size_t length    = std::strlen(text);

    std::size_t fit = 0;
    for (std::size_t i = 1; i <= length; ++i) {
        // 継続バイト (0b10xxxxxx) は文字の途中。幅の判定も打ち切りもせず、
        // 次の文字境界まで進める。
        if (i < length && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) {
            continue;
        }
        if (ImGui::CalcTextSize(text, text + i).x + ellipsisW > maxWidth) {
            break;
        }
        fit = i;
    }
    return std::string(text, fit) + ellipsis;
}

void LabelEllipsis(const char* text, float maxWidth)
{
    if (!text) {
        return;
    }
    ImGui::AlignTextToFramePadding();

    const std::string shown = ElideToWidth(text, maxWidth);
    ImGui::TextUnformatted(shown.c_str());
    // 縮めたときだけ全文をツールチップで補う。
    if (shown.size() != std::strlen(text) && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

PropertyRowScope BeginPropertyRow()
{
    PropertyRowScope row;
    row.key = ImGui::GetID("##fbzz_property_row");
    row.top = ImGui::GetCursorScreenPos().y;

    const ImGuiStyle& style = ImGui::GetStyle();
    const float height = ImGui::GetStateStorage()->GetFloat(row.key, ImGui::GetFrameHeight());

    // 行の横幅は「現在のインデント位置から利用可能幅いっぱい」。ウィンドウ基準ではなく
    // カーソル基準にしておくと、入れ子グループの行がインデントに合わせて内側に寄る。
    // 左右に少しだけはみ出させて余白ごと塗る。
    const float x0 = ImGui::GetCursorScreenPos().x - style.ItemInnerSpacing.x;
    const float x1 = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x
                   + style.ItemInnerSpacing.x;
    const ImVec2 lo{ x0, row.top - style.ItemSpacing.y * 0.5f };
    const ImVec2 hi{ x1, row.top + height + style.ItemSpacing.y * 0.5f };

    // ホバー判定は矩形の内外だけで行う。中身のウィジェットが ImGui のホバーを
    // 奪ってしまうため、行全体を対象にするには自前で当たり判定する必要がある。
    const ImVec2 mouse = ImGui::GetMousePos();
    const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                         mouse.x >= lo.x && mouse.x < hi.x &&
                         mouse.y >= lo.y && mouse.y < hi.y;

    if (hovered) {
        ImGui::GetWindowDrawList()->AddRectFilled(
            lo, hi, EditorTheme::ColorU32(ThemeColor::SurfaceHover, 0.75f), style.FrameRounding);
    }

    return row;
}

void EndPropertyRow(const PropertyRowScope& row)
{
    if (row.key == 0) {
        return;
    }
    // 中身を描き終えた時点のカーソルから実測高さを求め、次フレームの背景に使う。
    // ImGui は行末で改行済みなので ItemSpacing.y を引いて中身ぶんだけを取り出す。
    const float bottom = ImGui::GetCursorScreenPos().y;
    const float height = std::max(ImGui::GetFrameHeight(),
                                 bottom - row.top - ImGui::GetStyle().ItemSpacing.y);
    ImGui::GetStateStorage()->SetFloat(row.key, height);
}

PropertyRowScope BeginPropertyField(const char* label)
{
    ImGui::PushID(label);
    const PropertyRowScope row = BeginPropertyRow();

    PlacePropertyValue(DrawPropertyLabel(LOCT(label)));
    return row;
}

float DrawPropertyLabel(const char* label)
{
    const float column = PropertyLabelColumnWidth();
    const float available = ImGui::GetContentRegionAvail().x;
    const float font = ImGui::GetFontSize();
    const float labelWidth = column - ImGui::GetCursorPosX() - ImGui::GetStyle().ItemSpacing.x;
    const bool horizontal = labelWidth >= font * 3.0f && available - labelWidth >= font * 10.0f;
    LabelEllipsis(label, horizontal ? labelWidth : available);
    return horizontal ? column : 0.0f;
}

void PlacePropertyValue(float column, float trailingWidth)
{
    if (column > 0.0f) {
        ImGui::SameLine();
        if (ImGui::GetCursorPosX() < column) {
            ImGui::SetCursorPosX(column);
        }
    }
    ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - trailingWidth));
}

void EndPropertyField(const PropertyRowScope& row)
{
    EndPropertyRow(row);
    ImGui::PopID();
}

float ListRowToolbarWidth(bool removable)
{
    const int count = removable ? 3 : 2;
    return (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x)
         * static_cast<float>(count);
}

ListRowButtons ListRowToolbar(int index, int count, const ListRowToolbarOptions& options)
{
    const bool removable = options.removable;
    const bool sameLine = options.sameLine;
    ListRowButtons result;
    const ImGuiStyle& style = ImGui::GetStyle();

    if (sameLine) {
        ImGui::SameLine(0.0f, style.ItemSpacing.x);
    }
    result.moveUp = ListGlyphButton("##up", ListGlyph::Up, index > 0, "Move up");
    ImGui::SameLine(0.0f, style.ItemSpacing.x);
    result.moveDown = ListGlyphButton("##down", ListGlyph::Down, index + 1 < count, "Move down");
    if (removable) {
        ImGui::SameLine(0.0f, style.ItemSpacing.x);
        result.remove = ListGlyphButton("##remove", ListGlyph::Remove, true, "Remove this item");
    }
    return result;
}

ImGuiID ListScopeId()
{
    return ImGui::GetID("##fbzz_list_scope");
}

int ListRowDragHandle(ImGuiID listId, int index, bool& outInsertAfter)
{
    outInsertAfter = false;

    // つまみ自体はボタンとして描く (押しても何も起きないが、ホバー地色で掴めることが伝わる)。
    ListGlyphButton("##grip", ListGlyph::Grip, true, "Drag to reorder");
    const ImVec2 rowMin = ImGui::GetItemRectMin();
    const ImVec2 rowMax = ImGui::GetItemRectMax();

    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }

    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
        const ListReorderPayload payload{ listId, index };
        ImGui::SetDragDropPayload("FBZZ_LIST_ROW", &payload, sizeof(payload));
        ImGui::Text(LOCT("Move item %d"), index);
        ImGui::EndDragDropSource();
    }

    int draggedIndex = -1;
    if (ImGui::BeginDragDropTarget()) {
        // Component カードの並び替えと同じ規則:
        // Preview 中はガイド線だけを描き、実際の並び替えは Delivery の 1 回だけ返す。
        // 前後どちらへ挿すかはマウス位置で決め、線もその辺へ描いて結果と一致させる。
        constexpr ImGuiDragDropFlags kAcceptFlags =
            ImGuiDragDropFlags_AcceptBeforeDelivery
            | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload("FBZZ_LIST_ROW", kAcceptFlags)) {
            if (payload->Data && payload->DataSize == sizeof(ListReorderPayload)) {
                ListReorderPayload dragged{};
                std::memcpy(&dragged, payload->Data, sizeof(dragged));
                // 別のリストからのドラッグは受け付けない。
                if (dragged.listId == listId && dragged.index != index) {
                    const float mid = (rowMin.y + rowMax.y) * 0.5f;
                    const bool insertAfter = ImGui::GetMousePos().y >= mid;
                    const float lineY = insertAfter ? rowMax.y : rowMin.y;
                    // ガイド線は行の全幅へ引く (つまみの幅だけだと線が短すぎて見落とす)。
                    const float right = ImGui::GetWindowPos().x
                                      + ImGui::GetWindowContentRegionMax().x;
                    ImGui::GetWindowDrawList()->AddLine(
                        { rowMin.x, lineY }, { right, lineY },
                        EditorTheme::ColorU32(ThemeColor::Accent), 2.0f);
                    if (payload->IsDelivery()) {
                        draggedIndex   = dragged.index;
                        outInsertAfter = insertAfter;
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    return draggedIndex;
}

bool ListAddButton(std::size_t count, bool addable)
{
    ImGui::TextDisabled(LOCT("%zu item%s"), count, count == 1 ? "" : "s");
    if (!addable) {
        return false;
    }
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x);
    return ListGlyphButton("##add", ListGlyph::Add, true, "Add an item");
}

RightReserveScope BeginRightReserve(float reserve)
{
    RightReserveScope scope;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (!window || reserve <= 0.0f) {
        return scope;
    }

    scope.previousWorkRight = window->WorkRect.Max.x;
    scope.active = true;
    // 詰めすぎて幅が消えると値ウィジェットが潰れるので、最低限の幅は残す。
    const float minimum = window->WorkRect.Min.x + ImGui::GetFontSize() * 4.0f;
    window->WorkRect.Max.x = (std::max)(minimum, scope.previousWorkRight - reserve);
    return scope;
}

void EndRightReserve(const RightReserveScope& scope)
{
    if (!scope.active) {
        return;
    }
    if (ImGuiWindow* window = ImGui::GetCurrentWindow()) {
        window->WorkRect.Max.x = scope.previousWorkRight;
    }
}

bool BeginReferenceSlot(const char* id, const char* text, ReferenceSlotState state,
                        bool dropActive, int trailing)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float height = ImGui::GetFrameHeight();
    const float buttonSize = height;

    float width = ImGui::GetContentRegionAvail().x
                - (buttonSize + style.ItemSpacing.x) * static_cast<float>((std::max)(0, trailing));
    if (width < ImGui::GetFontSize() * 3.0f) {
        width = ImGui::GetContentRegionAvail().x;
    }
    width = std::max(width, 1.0f);

    const ImVec2 boxMin = ImGui::GetCursorScreenPos();
    const ImVec2 boxMax = { boxMin.x + width, boxMin.y + height };

    ImGui::PushID(id);
    ImGui::InvisibleButton("##slot", { width, height });
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked();

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(boxMin, boxMax,
        ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),
        style.FrameRounding);

    // 枠の色で状態を出す。ドラッグ中は「ここへ落とせる」を最優先で見せたいので
    // 型不一致より前に判定する (落とす前の話なので、今の中身の是非は二の次)。
    ImU32 border    = EditorTheme::ColorU32(ThemeColor::Border);
    float thickness = 1.0f;
    if (state == ReferenceSlotState::Invalid) {
        border    = EditorTheme::ColorU32(ThemeColor::Danger);
        thickness = 2.0f;
    }
    if (dropActive) {
        border    = EditorTheme::ColorU32(ThemeColor::Accent);
        thickness = 2.0f;
    }
    drawList->AddRect(boxMin, boxMax, border, style.FrameRounding, 0, thickness);

    // 左端の状態ドット。空 = 中抜き、割り当て済み = 塗り、型違い = 赤塗り。
    const float  dotRadius = height * 0.16f;
    const ImVec2 dotCenter = { boxMin.x + style.FramePadding.x + dotRadius,
                               (boxMin.y + boxMax.y) * 0.5f };
    const ImU32 dotColor =
        state == ReferenceSlotState::Assigned ? EditorTheme::ColorU32(ThemeColor::Accent)
      : state == ReferenceSlotState::Invalid  ? EditorTheme::ColorU32(ThemeColor::Danger)
                                              : EditorTheme::ColorU32(ThemeColor::TextFaint);
    if (state == ReferenceSlotState::Empty) {
        drawList->AddCircle(dotCenter, dotRadius, dotColor, 12, 1.4f);
    } else {
        drawList->AddCircleFilled(dotCenter, dotRadius, dotColor, 12);
    }

    // 本文。あふれたら先頭を省略して、名前の末尾 (識別に効く側) を残す。
    const float textLeft = dotCenter.x + dotRadius + style.ItemInnerSpacing.x;
    const float availW   = (std::max)(8.0f, boxMax.x - style.FramePadding.x - textLeft);
    const std::string shown = text ? ElideLeadingToWidth(text, availW) : std::string{};

    drawList->AddText(ImVec2{ textLeft, boxMin.y + (height - ImGui::GetTextLineHeight()) * 0.5f },
                      EditorTheme::ColorU32(state == ReferenceSlotState::Empty
                                                ? ThemeColor::TextFaint : ThemeColor::Text),
                      shown.c_str());
    return clicked;
}

ReferenceSlotButtons EndReferenceSlot(bool showPick, bool showClear)
{
    ReferenceSlotButtons result;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float buttonSize = ImGui::GetFrameHeight();
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    const auto glyphButton = [&](const char* id, bool isPick, const char* tip) {
        ImGui::SameLine(0.0f, style.ItemSpacing.x);
        if (ImGui::GetContentRegionAvail().x < buttonSize) {
            ImGui::NewLine();
        }
        const bool pressed = ImGui::Button(id, ImVec2{ buttonSize, buttonSize });
        const ImVec2 center = {
            (ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
            (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f
        };
        const bool hovered = ImGui::IsItemHovered();
        const ImU32 color = EditorTheme::ColorU32(hovered ? ThemeColor::Text
                                                          : ThemeColor::TextMuted);
        if (isPick) {
            DrawPickGlyph(drawList, center, buttonSize, color);
        } else {
            DrawClearGlyph(drawList, center, buttonSize, color);
        }
        if (hovered) {
            ImGui::SetTooltip("%s", LOCT(tip));
        }
        return pressed;
    };

    if (showPick) {
        result.pick  = glyphButton("##pick",  true,  "Pick from a list");
    }
    if (showClear) {
        result.clear = glyphButton("##clear", false, "Clear the reference");
    }
    return result;
}

} // namespace fbzz::editor::widgets
