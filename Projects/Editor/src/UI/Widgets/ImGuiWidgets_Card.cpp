/// @file    ImGuiWidgets_Card.cpp
/// @brief   コンポーネントヘッダー・カード・見出し・空状態・セクション見出しの描画。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ImGuiWidgetsInternal.hpp"

#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/LineBreaking.hpp>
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
#include <cstdarg>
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

/// @brief 見出しの帯に使う上下の余白を返す。
/// @return 上下の余白 [px]。
/// @note 見出しの帯に使う上下余白。文字の高さから作る薄い余白。
/// @note 既定の FramePadding は入力欄向けの高さで、読ませるだけの見出しには厚すぎる。
/// @note 1 枚あたり数 px がそのまま縦スクロール量になる。
float HeaderPadY()
{
    return std::max(2.0f, std::floor(ImGui::GetFontSize() * 0.14f));
}

/// @brief カードの地色を敷き、本文を字下げするスコープを開始する。
/// @param[in] storageId 前フレームの実測高さを保存する ImGui の ID 文字列。
/// @param[in] accent カードの強調色。
/// @param[in] left カードの左端のスクリーン X。
/// @param[in] right カードの右端のスクリーン X。
/// @param[in] roundTopCorners 上辺の角を丸めるか。false ならヘッダーの直下へ密着させる。
/// @return 開いた本文のスコープ。
/// @note カード地色の共通処理。前フレームの実測高さで矩形を先に敷き、字下げして返す。
/// @note left / right はスクリーン座標。呼び出し側がヘッダーの実測矩形をそのまま渡すことで、
/// @note ヘッダーと本文の左右端が必ず一致する。
ComponentBodyScope BeginCardCommon(const char* storageId, ImU32 accent,
                                   float left, float right, bool roundTopCorners)
{
    const CardMetrics metrics = Metrics();

    ComponentBodyScope scope;
    scope.key    = ImGui::GetID(storageId);
    scope.top    = ImGui::GetCursorScreenPos().y;
    scope.left   = left;
    scope.right  = right;
    scope.indent = metrics.indent;
    scope.active = true;

    const ImGuiStyle& style = ImGui::GetStyle();
    const float height = ImGui::GetStateStorage()->GetFloat(scope.key, ImGui::GetFrameHeight());

    // コンポーネント本文 (roundTopCorners == false) はヘッダーの直下へ密着させる。
    // ImGui はヘッダー描画後に ItemSpacing.y だけカーソルを送るので、その分だけ上へ戻す。
    const float topPad = roundTopCorners ? style.ItemSpacing.y * 0.5f : style.ItemSpacing.y;
    const ImVec2 lo{ left,  scope.top - topPad };
    const ImVec2 hi{ right, scope.top + height + style.ItemSpacing.y * 0.5f };

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(lo, hi, EditorTheme::ColorU32(ThemeColor::Surface, 0.55f),
                            style.FrameRounding,
                            roundTopCorners ? ImDrawFlags_RoundCornersAll
                                            : ImDrawFlags_RoundCornersBottom);
    if (accent != 0) {
        // ヘッダーの帯をそのまま本文へ延長し、1 コンポーネントの縦の範囲を示す。
        // 太さは Metrics() 由来でヘッダーと同一。別々に決めると継ぎ目で段差になる。
        const ImU32 soft = (accent & 0x00FFFFFFu) | (70u << IM_COL32_A_SHIFT);
        drawList->AddRectFilled(lo, { lo.x + metrics.accent, hi.y }, soft,
                                style.FrameRounding, ImDrawFlags_RoundCornersBottomLeft);
    } else {
        drawList->AddRect(lo, hi, EditorTheme::ColorU32(ThemeColor::Border, 0.6f),
                          style.FrameRounding, ImDrawFlags_RoundCornersAll, 1.0f);
    }

    ImGui::Indent(scope.indent);
    return scope;
}

void EndCardCommon(const ComponentBodyScope& scope)
{
    if (!scope.active) {
        return;
    }
    ImGui::Unindent(scope.indent);
    // 中身を描き終えた時点のカーソルから実測高さを求め、次フレームの地色に使う。
    const float bottom = ImGui::GetCursorScreenPos().y;
    const float height = std::max(ImGui::GetFrameHeight(),
                                  bottom - scope.top - ImGui::GetStyle().ItemSpacing.y);
    ImGui::GetStateStorage()->SetFloat(scope.key, height);
}

} // namespace

namespace internal {

CardMetrics Metrics()
{
    const float font = ImGui::GetFontSize();
    CardMetrics metrics;
    metrics.accent = std::max(2.0f, std::floor(font * 0.22f));
    metrics.indent = std::floor(font * 0.50f);
    return metrics;
}

} // namespace internal

const std::unordered_set<ImGuiID>& ComponentHeaderStateIds()
{
    return State().headerStateIds;
}

ComponentHeaderResult ComponentHeader(const char* label, ImU32 accent,
                                       bool* enabled, bool defaultOpen,
                                       const ComponentReorderTarget& reorder,
                                       const ComponentToggleOptions& toggle)
{
    ComponentHeaderResult result;
    const ImGuiStyle& style = ImGui::GetStyle();
    const CardMetrics metrics = Metrics();

    ImGui::PushID(label);

    // ヘッダーを描く前の行頭と右端を控える。枠付き CollapsingHeader の矩形は
    // WindowPadding.x * 0.5 だけ左右へはみ出すが、ラベルははみ出す前の位置を基準に置かれる。
    // GetItemRect から重ね描きの座標を作るとその差分だけ左へずれる。
    const ImVec2 startPos     = ImGui::GetCursorScreenPos();
    const float  contentRight = startPos.x + ImGui::GetContentRegionAvail().x;

    // 見出しだけ本文より 1 段大きい文字で組み、「名前 > 値の名前」の主従を大きさでも伝える。
    // PushFont には倍率を掛ける前の値 (style.FontSizeBase) を渡すこと。GetFontSize() は
    // 倍率適用後なので、渡すと UI スケールが二重に掛かる (ImGui 1.92 の仕様)。
    // ここで押した文字サイズは矢印・チェック・⋯ にも効き、帯の高さも追従する。
    // 整数へ丸めるのは、半端な値だとラスタライズがにじんで細くぼやけて見えるため。
    constexpr float kTitleScale = 1.15f;
    ImGui::PushFont(nullptr, std::floor(style.FontSizeBase * kTitleScale));

    // 帯の高さは見出しの文字に寄り添うぶんだけ (HeaderPadY)。PushFont 後に呼ぶこと。
    // 色は CollapsingHeader の 3 状態を Surface 系へ寄せ、選択色 (青) を出さない
    // (既定の Header 色だと「開いているだけ」のカードが全部強調される)。
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { style.FramePadding.x, HeaderPadY() });
    ImGui::PushStyleColor(ImGuiCol_Header,        EditorTheme::ColorU32(ThemeColor::SurfaceRaised));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorTheme::ColorU32(ThemeColor::SurfaceHover));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,  EditorTheme::ColorU32(ThemeColor::SurfaceHover));

    // ラベルは "##" で伏せ、矢印だけを ImGui に描かせる。標準の並び
    // (Checkbox → SameLine → CollapsingHeader) だとカードの左端がギザギザになる。
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_AllowOverlap;
    if (defaultOpen) {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    }
    // 折り畳み状態の保存先 ID を名乗っておく (EditorApp が永続化対象を絞るのに使う)。
    // CollapsingHeader は GetID("##hdr") をキーにウィンドウの StateStorage へ開閉を書く。
    State().headerStateIds.insert(ImGui::GetID("##hdr"));
    result.open = ImGui::CollapsingHeader("##hdr", flags);

    // ヘッダー自体をドラッグ元 / ドロップ先にする。メニューや有効チェックを対象にすると
    // 既存のクリック操作と競合するので、境界を表すヘッダーだけに限定する。
    // 掴めるのは並び替え可能なカードだけ。全カードがペイロードを撒くと、落としても何も
    // 起きないカードができ、保存データにも余計なキーが混ざる。
    if (reorder) {
        // ペイロード名はリスト (scope) ごとに分ける。ImGui のペイロード名は
        // 32 バイト上限なので、prefix 13 文字 + scope は 18 文字以内に収めること。
        char payloadType[32];
        std::snprintf(payloadType, sizeof(payloadType), "FBZZ_REORDER_%s", reorder.scope);
        const char* dragKey = reorder.dragKey ? reorder.dragKey : label;

        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            ImGui::SetDragDropPayload(payloadType, dragKey, std::strlen(dragKey) + 1);
            ImGui::Text(LOCT("Move %s"), label);
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            // Preview 中に順序を書き換えると、同じフレームの描画順と保存順がずれる。
            // ドロップラインだけを Preview で描き、順序変更は Delivery の 1 回だけ実行する。
            constexpr ImGuiDragDropFlags kAcceptFlags =
                ImGuiDragDropFlags_AcceptBeforeDelivery
                | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
            if (const ImGuiPayload* payload =
                    ImGui::AcceptDragDropPayload(payloadType, kAcceptFlags)) {
                const char* dragged = static_cast<const char*>(payload->Data);
                const bool valid = dragged != nullptr
                                && payload->DataSize > 0
                                && std::memchr(dragged, '\0', payload->DataSize) != nullptr
                                && dragged[0] != '\0'
                                && std::strcmp(dragged, dragKey) != 0;
                if (valid) {
                    const ImVec2 dropMin = ImGui::GetItemRectMin();
                    const ImVec2 dropMax = ImGui::GetItemRectMax();

                    // カードの上半分なら手前へ、下半分なら後ろへ挿入する。
                    // ガイド線も同じ辺へ描いて見た目と結果を一致させる。挿入位置を固定にすると
                    // 線の指す位置と着地が 1 枚ずれ、最後尾へは移動できなくなる。
                    const float mid = (dropMin.y + dropMax.y) * 0.5f;
                    const bool  insertAfter = ImGui::GetMousePos().y >= mid;
                    const float lineY = insertAfter ? dropMax.y : dropMin.y;
                    ImGui::GetWindowDrawList()->AddLine(
                        { dropMin.x, lineY }, { dropMax.x, lineY },
                        EditorTheme::ColorU32(ThemeColor::Accent), 2.0f);
                    if (payload->IsDelivery()) {
                        reorder.onDrop(dragged, insertAfter);
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
    }

    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();

    result.rectMin = ImGui::GetItemRectMin();
    result.rectMax = ImGui::GetItemRectMax();
    // 右クリックでも ⋯ と同じメニューを開けるようにする (押しやすさのため)。
    const bool headerRightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);

    const float centerY = (result.rectMin.y + result.rectMax.y) * 0.5f;
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    // 左端のカテゴリ帯。折り畳んでいても出して、系統を色で拾えるようにする。
    drawList->AddRectFilled(result.rectMin,
                            { result.rectMin.x + metrics.accent, result.rectMax.y },
                            accent, style.FrameRounding, ImDrawFlags_RoundCornersLeft);

    // 矢印のぶんだけ空けた位置から、チェックボックスと名前をヘッダーへ重ねる。枠付きツリーノードのラベル開始 X は ImGui 内部で
    // CursorPos.x + FontSize + FramePadding.x * 3 (矢印幅 + 余白) なので、ここを合わせないと矢印と文字が重なる / 不自然に離れる。
    float x = startPos.x + ImGui::GetFontSize() + style.FramePadding.x * 3.0f;

    // チェックの枠は「持たないコンポーネントでも」必ず確保する: 無いと Transform (チェック無し) だけ名前が左へ寄り、Inspector を縦に見たとき見出しの左端がぎざぎざになる。
    // チェックの大きさは FramePadding 依存なので帯と同じ薄い余白で描く (既定値のままだと帯より背が高くなり上下がはみ出す)。
    const float boxH = ImGui::GetFontSize() + HeaderPadY() * 2.0f;
    if (enabled) {
        ImGui::SameLine();
        ImGui::SetCursorScreenPos({ x, centerY - boxH * 0.5f });
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { style.FramePadding.x, HeaderPadY() });
        ImGui::BeginDisabled(!toggle.editable);
        ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, toggle.mixed);
        result.enabledChanged = ImGui::Checkbox("##en", enabled);
        if (result.enabledChanged && toggle.mixed) {
            *enabled = true;
        }
        ImGui::PopItemFlag();
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            const char* tooltip = !toggle.editable && toggle.unavailableReason ? toggle.unavailableReason
                : toggle.mixed ? LOCT("The enabled state is mixed. Checking it enables all targets.")
                : LOCT(*enabled ? "Enabled - uncheck to disable this component"
                                : "Disabled - check to enable this component");
            ImGui::SetTooltip("%s", tooltip);
        }
    }
    x += boxH + style.ItemInnerSpacing.x;

    // ⋯ ボタンのぶんを先に確保してから名前を描く。長い名前がボタンへ食い込むと
    // 「押せるはずのものが文字で潰れている」状態になるため、名前側を省略する。
    const float btn        = std::max(ImGui::GetFontSize(), boxH * 0.85f);
    const float labelAvail = std::max(ImGui::GetFontSize(),
                                      contentRight - btn - style.ItemInnerSpacing.x - x);

    // 表示だけを訳す。ID は上の PushID(label) が原文から作っているので、
    // カードの開閉状態 (EditorSettings::panelState.inspectorSections) は言語を跨いで保たれる。
    const char* localized = LOCT(label);

    const std::string shown      = ElideToWidth(localized, labelAvail);
    const char*       shownLabel = shown.c_str();

    // 無効なコンポーネントは名前を沈める。値まで読む前に「効いていない」と分かる。
    const bool dimmed = enabled && !toggle.mixed && !*enabled;
    ImGui::SameLine();
    ImGui::SetCursorScreenPos({ x, centerY - ImGui::GetTextLineHeight() * 0.5f });
    ImGui::PushStyleColor(ImGuiCol_Text,
        EditorTheme::Color(dimmed ? ThemeColor::TextFaint : ThemeColor::Text));
    // 大きさは変えず太さだけ差し替える。渡すのは上の PushFont と同じ «倍率前» の値。
    // GetFontSize() は倍率適用後なので、渡すと UI スケールが二重に掛かる。
    ImGui::PushFont(EditorTheme::HeadingFont(), std::floor(style.FontSizeBase * kTitleScale));
    ImGui::TextUnformatted(shownLabel);
    ImGui::PopFont();
    ImGui::PopStyleColor();
    if (shownLabel != label && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", label);
    }

    // ⋯ メニュー。作業領域の右端へ寄せる (ヘッダー矩形の右端はパディング分はみ出すので使わない)。
    ImGui::SameLine();
    ImGui::SetCursorScreenPos({ contentRight - btn, centerY - btn * 0.5f });
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    const bool menuButtonClicked = ImGui::Button("##opt", { btn, btn });
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    const bool menuHovered = ImGui::IsItemHovered();

    // 3 点は自前で描く。ASCII 中心のフォントに縦三点のグリフが無いため。
    const ImVec2 dotCenter = { (ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                               centerY };
    const ImU32 dotColor = EditorTheme::ColorU32(menuHovered ? ThemeColor::Text
                                                            : ThemeColor::TextMuted);
    const float dotStep   = std::max(3.0f, ImGui::GetFontSize() * 0.28f);
    const float dotRadius = std::max(1.0f, ImGui::GetFontSize() * 0.11f);
    for (int i = -1; i <= 1; ++i)
        drawList->AddCircleFilled({ dotCenter.x + dotStep * static_cast<float>(i), dotCenter.y },
                                  dotRadius, dotColor, 8);
    if (menuHovered) {
        ImGui::SetTooltip("%s", LOCT("Component options (right-click the header works too)"));
    }

    result.menuClicked = menuButtonClicked || headerRightClicked;

    // 見出し用に押した 1 段大きい文字サイズを戻す
    ImGui::PopFont();
    ImGui::PopID();
    return result;
}

ComponentBodyScope BeginComponentBody(const ComponentHeaderResult& header, ImU32 accent)
{
    return BeginCardCommon("##fbzz_comp_body", accent,
                           header.rectMin.x, header.rectMax.x, false);
}

void EndComponentBody(const ComponentBodyScope& body)
{
    EndCardCommon(body);
}

ComponentBodyScope BeginCard()
{
    // 単独カードはヘッダーを持たないので自前で矩形を作る。
    // 枠付き CollapsingHeader と同じだけ左右へはみ出させ、
    // 下に続くコンポーネントカードと左右端をそろえる (揃っていないと段差に見える)。
    const float extend = std::floor(ImGui::GetStyle().WindowPadding.x * 0.5f);
    const float left   = ImGui::GetCursorScreenPos().x - extend;
    const float right  = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x + extend;
    return BeginCardCommon("##fbzz_card", 0, left, right, true);
}

void EndCard(const ComponentBodyScope& card)
{
    EndCardCommon(card);
}

void BeginHeadingFont(float scale)
{
    // PushFont には倍率を掛ける前の値 (style.FontSizeBase) を渡す。GetFontSize() は
    // 倍率適用後なので、渡すと UI スケールが二重に掛かる (ImGui 1.92 の仕様)。
    // 半端な値はラスタライズがにじむので整数へ丸める。
    const float size = std::floor(ImGui::GetStyle().FontSizeBase * scale);
    ImGui::PushFont(EditorTheme::HeadingFont(), size);
}

void EndHeadingFont()
{
    ImGui::PopFont();
}

bool EmptyState(const char* icon, const char* title, const char* hint, const char* actionLabel)
{
    const ImVec2 available = ImGui::GetContentRegionAvail();
    // 高さが取れないほど狭い枠に中央寄せすると、上へ飛び出して読めなくなる。
    // そのときは «ただの 1 行» に落とす (今までの見た目と同じ)。
    const bool roomy = available.y > ImGui::GetTextLineHeightWithSpacing() * 6.0f;

    // 次に描くものを枠の中央へ寄せる。ImGui は «自分の幅» を描く前に知らないので、
    // 幅は呼び出し側が測って渡す。
    const auto centerFor = [&available](float width) {
        const float indent = (available.x - width) * 0.5f;
        if (indent > 0.0f) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
        }
    };

    if (roomy) {
        // 上下の余りを 1:2 で分け、視線の高さ (やや上) に置く。
        ImGui::Dummy({ 0.0f, available.y * 0.28f });
    }

    if (icon != nullptr && icon[0] != '\0') {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextFaint));
        BeginHeadingFont(2.6f);
        centerFor(ImGui::CalcTextSize(icon).x);
        ImGui::TextUnformatted(icon);
        EndHeadingFont();
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextMuted));
    BeginHeadingFont(1.1f);
    centerFor(ImGui::CalcTextSize(title).x);
    ImGui::TextUnformatted(title);
    EndHeadingFont();
    ImGui::PopStyleColor();

    if (hint != nullptr && hint[0] != '\0') {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextFaint));
        // 一言は折り返す。窓が細いパネル (Inspector) では 1 行に収まらない。
        const float wrapWidth = (std::min)(available.x, ImGui::GetFontSize() * 24.0f);
        centerFor((std::min)(wrapWidth, ImGui::CalcTextSize(hint).x));
        WrappedText(hint, wrapWidth);
        ImGui::PopStyleColor();
    }

    bool pressed = false;
    if (actionLabel != nullptr && actionLabel[0] != '\0') {
        ImGui::Spacing();
        const float buttonWidth =
            ImGui::CalcTextSize(actionLabel).x + ImGui::GetStyle().FramePadding.x * 4.0f;
        centerFor(buttonWidth);
        pressed = ImGui::Button(actionLabel, { buttonWidth, 0.0f });
    }
    return pressed;
}

float Animate(ImGuiID id, float target, float speed)
{
    ImGuiStorage* storage = ImGui::GetStateStorage();
    if (storage == nullptr) {
        return target;
    }

    const float current = storage->GetFloat(id, target);
    const float deltaTime = ImGui::GetIO().DeltaTime > 0.0f ? ImGui::GetIO().DeltaTime
                                                            : (1.0f / 60.0f);
    // 指数で寄せる。線形だと «止まる瞬間» が見えて機械的になる。
    // 1 フレームが長いときに行き過ぎないよう、寄せる割合は 1 で止める。
    const float t = (std::min)(deltaTime * speed, 1.0f);
    float next = current + (target - current) * t;
    // 端に十分近づいたら吸い付ける。残り続けると毎フレーム再描画の理由になる。
    if (std::fabs(target - next) < 0.001f) {
        next = target;
    }

    storage->SetFloat(id, next);
    return next;
}

void SectionHeader(const char* label)
{
    // 左のブランドライン、見出し、残り幅の細い罫線を一行で描く: SeparatorText の標準表現だけでは情報階層が弱く、長い Inspector で区切りを見失う。
    // 直前の行と密着すると見出しが本文の続きに見えるので、上に一拍入れてから描く。
    ImGui::Spacing();

    // 帯の太さと余白はコンポーネントカードと同じ Metrics() から取る: px 直値だと UI スケールを変えたときカードの帯と太さが食い違い、同じ役割の線に見えなくなる。
    const CardMetrics metrics = Metrics();
    const float gap = std::floor(ImGui::GetFontSize() * 0.55f);

    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const float lineHeight = ImGui::GetTextLineHeight();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(
        cursor,
        { cursor.x + metrics.accent, cursor.y + lineHeight },
        EditorTheme::ColorU32(ThemeColor::Accent),
        metrics.accent * 0.5f);

    ImGui::SetCursorScreenPos({ cursor.x + metrics.accent + gap, cursor.y });
    ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Text));
    // 大きさは変えず太さだけ変える。ここで大きくすると行の高さが動いて、
    // 上で測った lineHeight とブランドラインの長さが合わなくなる。
    BeginHeadingFont(1.0f);
    // 見出しは ID を作らない純粋な描画なので、素の訳で足りる。
    ImGui::TextUnformatted(LOCT(label));
    EndHeadingFont();
    ImGui::PopStyleColor();

    const ImVec2 textMax = ImGui::GetItemRectMax();
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    if (textMax.x + gap * 2.0f < right) {
        const float y = cursor.y + lineHeight * 0.5f;
        drawList->AddLine(
            { textMax.x + gap * 2.0f, y },
            { right, y },
            EditorTheme::ColorU32(ThemeColor::Border));
    }
}

void ColoredText(const char* text, ImVec4 color)
{
    ImGui::TextColored(color, "%s", text);
}

void NoteText(const char* text)
{
    NoteText(text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
}

void NoteText(const char* text, const ImVec4& color)
{
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    WrappedText(text);
    ImGui::PopStyleColor();
}

void WrappedText(const char* text, float width)
{
    if (width <= 0.0f) {
        // 中身に合わせて伸びるウィンドウ (ツールチップなど) は «右端» が中身で決まる。そこで折り返すと幅が縮み続けるので、文字数で決めた幅を使う。
        constexpr float AUTO_SIZED_WIDTH_IN_FONTS = 32.0f;
        const bool autoSized = (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
        width = autoSized ? ImGui::GetFontSize() * AUTO_SIZED_WIDTH_IN_FONTS : ImGui::GetContentRegionAvail().x;
    }
    ImFontBaked* font = ImGui::GetFontBaked();
    const std::string lines = BreakLines(text, width, [font](unsigned int code) { return font->GetCharAdvance(static_cast<ImWchar>(code)); });
    ImGui::TextUnformatted(lines.c_str(), lines.c_str() + lines.size());
}

void TextWrapped(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    const char* begin = nullptr;
    const char* end = nullptr;
    ImFormatStringToTempBufferV(&begin, &end, format, args);
    va_end(args);
    WrappedText(std::string(begin, end).c_str());
}

void ReadOnlyText(const char* label, const char* text)
{
    const auto row = BeginPropertyField(label);
    LabelEllipsis(text, ImGui::GetContentRegionAvail().x);
    EndPropertyField(row);
}

} // namespace fbzz::editor::widgets
