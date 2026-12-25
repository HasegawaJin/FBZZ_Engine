/// @file    ImGuiWidgets_Input.cpp
/// @brief   数値・色・式入力・範囲・軸ドラッグなどの入力ウィジェット。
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

/// @note 四則と括弧だけの再帰下降パーサー。関数も変数も持たない。
/// @note それ以上を入れない: ここは «暗算の代わり» で式言語が欲しい場所ではなく、sin や変数を足すと打ち間違いの結果が «それらしい値» になって気付けなくなる。
struct ExpressionParser {
    const char* cursor = nullptr; ///< 読み取り位置。文字列の現在位置を指す。
    bool        ok     = true; ///< 構文エラーが無ければ true。

    void SkipBlanks()
    {
        while (*cursor == ' ' || *cursor == '\t') {
            ++cursor;
        }
    }

    float ParsePrimary()
    {
        SkipBlanks();
        if (*cursor == '(') {
            ++cursor;
            const float inner = ParseSum();
            SkipBlanks();
            if (*cursor == ')') {
                ++cursor;
            } else {
                ok = false;
            }
            return inner;
        }
        if (*cursor == '+') {
            ++cursor;
            return ParsePrimary();
        }
        if (*cursor == '-') {
            ++cursor;
            return -ParsePrimary();
        }

        char* end = nullptr;
        const float parsed = std::strtof(cursor, &end);
        if (end == cursor) {
            ok = false;
            return 0.0f;
        }
        cursor = end;
        return parsed;
    }

    float ParseProduct()
    {
        float left = ParsePrimary();
        for (;;) {
            SkipBlanks();
            if (*cursor == '*') {
                ++cursor;
                left *= ParsePrimary();
            } else if (*cursor == '/') {
                ++cursor;
                const float right = ParsePrimary();
                // 0 除算は inf を返さず «読めなかった» 扱いにする。inf が値へ入ると
                // そのオブジェクトは以降どの操作でも戻せなくなる。
                if (right == 0.0f) {
                    ok = false;
                    return 0.0f;
                }
                left /= right;
            } else {
                return left;
            }
        }
    }

    float ParseSum()
    {
        float left = ParseProduct();
        for (;;) {
            SkipBlanks();
            if (*cursor == '+') {
                ++cursor;
                left += ParseProduct();
            } else if (*cursor == '-') {
                ++cursor;
                left -= ParseProduct();
            } else {
                return left;
            }
        }
    }
};

static bool DrawFloatExpression(const char* id, float& value, float speed, float min, float max,
                                const char* fmt, ImGuiSliderFlags flags, bool mixed)
{
    auto& ws = State();
    const ImGuiID itemId = ImGui::GetID(id);
    const bool alignRight = (flags & ImGuiSliderFlags_AlignValueRight) != 0;

    if (ws.expressionEditId == itemId) {
        ImGui::PushID(id);
        if (ws.expressionJustOpened) {
            ImGui::SetKeyboardFocusHere();
            ws.expressionJustOpened = false;
        }
        const bool submitted = ImGui::InputText(
            "##expr", ws.expressionBuffer, sizeof(ws.expressionBuffer),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll |
            (alignRight ? ImGuiInputTextFlags_AlignRight : 0));
        // Enter だけでなくフォーカスが外れたときも確定する。打ちっぱなしで
        // 別の欄へ移ったときに «入力欄が残り続ける» のを避ける。
        const bool finished = submitted || ImGui::IsItemDeactivated();
        ImGui::PopID();
        if (!finished) {
            return false;
        }

        ws.expressionEditId = 0;
        float parsed = value;
        if (!EvaluateExpression(ws.expressionBuffer, parsed)) {
            return false;
        }
        if (max > min) {
            parsed = std::clamp(parsed, min, max);
        }
        if (parsed == value && !mixed) {
            return false;
        }
        value = parsed;
        return true;
    }

    const char* display = mixed ? "—" : (fmt ? fmt : "%.3f");
    const bool changed = ImGui::DragFloat(id, &value, speed, min, max, display,
        flags | ImGuiSliderFlags_NoInput | (alignRight ? 0 : ImGuiSliderFlags_AlignValueLeft));

    // タイプ入力へ入る条件は ImGui の既定 (Ctrl+Click) に、ダブルクリックを足したもの。
    const ImGuiIO& io = ImGui::GetIO();
    const bool wantsTyping = ImGui::IsItemHovered() &&
        ((io.KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) ||
         ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
    if (wantsTyping) {
        ws.expressionEditId     = itemId;
        ws.expressionJustOpened = true;
        std::snprintf(ws.expressionBuffer, sizeof(ws.expressionBuffer), "%.9g", static_cast<double>(value));
    }
    return changed;
}

/// @brief 軸番号に対応する軸マーカーの色を返す。
/// @param[in] axis 軸の番号。0=X、1=Y、2=Z、それ以外=W。
/// @return 軸の色。
/// @note 軸色 (X=赤 / Y=緑 / Z=青 / W=灰)。彩度は抑えめにして暗色テーマで浮かないようにする。
ImU32 AxisMarkerColor(int axis)
{
    switch (axis) {
    case 0:
        return IM_COL32(214, 87, 96, 255);
    case 1:
        return IM_COL32(126, 190, 92, 255);
    case 2:
        return IM_COL32(84, 148, 224, 255);
    default:
        return IM_COL32(150, 150, 158, 255);
    }
}

const char* AxisLetter(int axis)
{
    static constexpr const char* kLetters[] = { "X", "Y", "Z", "W" };
    return kLetters[axis < 0 ? 0 : (axis > 3 ? 3 : axis)];
}

/// @brief 施錠アイコンを描く。
/// @param[in,out] drawList 描画先。
/// @param[in] center 中心のスクリーン座標。
/// @param[in] size アイコンの大きさ [px]。
/// @param[in] locked 施錠した状態を描くか。
/// @param[in] color 線の色。
/// @note 施錠アイコン。フォントの絵文字に依存しないよう自前で描く。
/// @note このエディターの ImGui フォントは ASCII 中心で鍵やチェーンのグリフを持たないため、文字を諦めて図形で描けばフォント差し替えの影響も受けない。
void DrawLockGlyph(ImDrawList* drawList, ImVec2 center, float size, bool locked, ImU32 color)
{
    const float bodyW  = size * 0.62f;
    const float bodyH  = size * 0.44f;
    const float radius = bodyW * 0.32f;
    // シャックル上端から本体下端までを center に対して縦中央へ収める。
    const float glyphH  = bodyH + radius;
    const float bodyTop = center.y + glyphH * 0.5f - bodyH;

    const ImVec2 bodyMin{ center.x - bodyW * 0.5f, bodyTop };
    const ImVec2 bodyMax{ bodyMin.x + bodyW, bodyTop + bodyH };
    drawList->AddRectFilled(bodyMin, bodyMax, color, size * 0.10f);

    // シャックル (上部の弧)。開錠時は右へずらして「外れている」ことを形で示す。
    // IM_PI は imgui_internal.h 側の定義なので、ここでは自前の定数を使う。
    constexpr float kPi = 3.14159265f;
    const float cx = center.x + (locked ? 0.0f : radius);
    drawList->PathClear();
    drawList->PathArcTo({ cx, bodyTop }, radius, kPi, kPi * 2.0f, 12);
    drawList->PathStroke(color, ImDrawFlags_None, std::max(1.0f, size * 0.10f));
}

} // namespace

bool ItemCombo(const char* label, int* current, const char* const items[], int count)
{
    const auto translate = [](void* data, int index) { return LOCT(static_cast<const char* const*>(data)[index]); };
    return ImGui::Combo(label, current, translate, const_cast<const char**>(items), count);
}

bool ItemCombo(const char* label, int* current, const char* zeroSeparatedItems)
{
    std::vector<const char*> items;
    for (const char* item = zeroSeparatedItems; *item != '\0'; item += std::strlen(item) + 1) {
        items.push_back(item);
    }
    return ItemCombo(label, current, items.data(), static_cast<int>(items.size()));
}

bool InputString(const char* label, std::string& value, std::size_t capacity)
{
    // ImGui::InputText は生バッファしか受け取らないため、毎回作り直して書き戻す。
    // capacity より現在値が長い場合は現在値に合わせる (切り詰めて黙って壊さない)。
    std::vector<char> buffer((std::max)(capacity, value.size() + 2), '\0');
    std::memcpy(buffer.data(), value.data(), value.size());
    if (!ImGui::InputText(LOC(label), buffer.data(), buffer.size())) {
        return false;
    }
    value = buffer.data();
    return true;
}

ImTextureID ToImTextureID(void* ptr)
{
    return static_cast<ImTextureID>(std::bit_cast<std::uintptr_t>(ptr));
}

bool UpdateDragAutoScroll(const DragAutoScrollOptions& options)
{
    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    if (!window) {
        return false;
    }
    // InnerClipRect はスクロール量を含まない、現在画面に見えているコンテンツ領域。
    // GetWindowContentRegionMin/Max はスクロール量を含むため、画面端判定には使わない。
    return UpdateDragAutoScroll(window->InnerClipRect.Min, window->InnerClipRect.Max, options);
}

bool UpdateDragAutoScroll(const ImVec2& regionMin, const ImVec2& regionMax,
                          const DragAutoScrollOptions& options)
{
    // Payload が無いときは通常のマウス移動なので、スクロールを発生させない。
    if (!ImGui::IsDragDropActive()) {
        return false;
    }
    if (options.edgeSize <= 0.0f || options.maxSpeed <= 0.0f) {
        return false;
    }
    if (regionMax.x <= regionMin.x || regionMax.y <= regionMin.y) {
        return false;
    }
    if (!ImGui::IsMouseHoveringRect(regionMin, regionMax, false)) {
        return false;
    }

    const float edgeSize = options.edgeSize;
    const float mouseY = ImGui::GetIO().MousePos.y;
    float intensity = 0.0f;
    float direction = 0.0f;
    if (mouseY < regionMin.y + edgeSize) {
        intensity = 1.0f - std::clamp((mouseY - regionMin.y) / edgeSize, 0.0f, 1.0f);
        direction = -1.0f;
    } else if (mouseY > regionMax.y - edgeSize) {
        intensity = 1.0f - std::clamp((regionMax.y - mouseY) / edgeSize, 0.0f, 1.0f);
        direction = 1.0f;
    }
    if (intensity <= 0.0f) {
        return false;
    }

    // 端に近いほど加速させる。線形速度だと帯の入口で急に速く感じるため、
    // 二乗カーブで微調整しやすく、端では十分な速度になるようにする。
    const float deltaTime = ImGui::GetIO().DeltaTime > 0.0f
        ? ImGui::GetIO().DeltaTime : (1.0f / 60.0f);
    const float speed = options.maxSpeed * intensity * intensity;
    const float current = ImGui::GetScrollY();
    const float target = std::clamp(current + direction * speed * deltaTime,
                                    0.0f, ImGui::GetScrollMaxY());
    if (std::abs(target - current) <= 0.001f) {
        return false;
    }

    ImGui::SetScrollY(target);
    return true;
}

/// @name 既存ウィジェット
bool DragVec3(const char* label, math::Vector3& v, float speed, float min, float max)
{
    // ラベル列は Inspector 共通の幅を使い、成分は軸色付きにする
    // (固定 px 幅だと UI スケールでラベルが切れ、Reflector 生成の行とも左端が揃わない)。
    const PropertyRowScope row = BeginPropertyField(label);
    float arr[3] = { v.x, v.y, v.z };
    const bool changed = DragAxes("##v", arr, 3, speed, min, max);
    if (changed) {
        v.x = arr[0];
        v.y = arr[1];
        v.z = arr[2];
    }
    EndPropertyField(row);
    return changed;
}

bool ColorEdit3(const char* label, math::Vector3& color)
{
    float arr[3] = { color.x, color.y, color.z };
    const bool changed = property::ColorEdit3(label, arr);
    if (changed) {
        color.x = arr[0];
        color.y = arr[1];
        color.z = arr[2];
    }
    return changed;
}

bool ColorEdit4(const char* label, math::Vector4& color)
{
    float values[] = { color.x, color.y, color.z, color.w };
    if (!property::ColorEdit4(label, values)) {
        return false;
    }
    color = { values[0], values[1], values[2], values[3] };
    return true;
}

bool CheckboxMixed(const char* label, bool& value, bool mixed)
{
    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
    const bool changed = ImGui::Checkbox(label, &value);
    ImGui::PopItemFlag();
    return changed;
}

bool EvaluateExpression(const char* text, float& out)
{
    if (text == nullptr || text[0] == '\0') {
        return false;
    }

    ExpressionParser parser{ text, true };
    const float value = parser.ParseSum();
    parser.SkipBlanks();
    // 末尾に読み残しがあるのは «式として読めなかった» ということ。
    // ここを通すと "12abc" が 12 になり、打ち間違いが黙って通る。
    if (!parser.ok || *parser.cursor != '\0') {
        return false;
    }
    if (!std::isfinite(value)) {
        return false;
    }

    out = value;
    return true;
}

bool DragFloatExpr(const char* id, float& value, float speed, float min, float max,
                   const char* fmt, ImGuiSliderFlags flags)
{
    return DrawFloatExpression(id, value, speed, min, max, fmt, flags, false);
}

bool DragIntExpr(const char* id, int& value, float speed, int min, int max,
                 const char* fmt, ImGuiSliderFlags flags)
{
    auto& ws = State();
    const ImGuiID itemId = ImGui::GetID(id);

    if (ws.expressionEditId == itemId) {
        ImGui::PushID(id);
        if (ws.expressionJustOpened) {
            ImGui::SetKeyboardFocusHere();
            ws.expressionJustOpened = false;
        }
        const bool submitted = ImGui::InputText(
            "##expr", ws.expressionBuffer, sizeof(ws.expressionBuffer),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        const bool finished = submitted || ImGui::IsItemDeactivated();
        ImGui::PopID();
        if (!finished) {
            return false;
        }

        ws.expressionEditId = 0;
        float parsed = static_cast<float>(value);
        if (!EvaluateExpression(ws.expressionBuffer, parsed)) {
            return false;
        }
        // 1920/7 のような割り切れない式でも «一番近い整数» を返す。切り捨てだと
        // 打った式と 1 ずれた値が入り、原因が式なのか丸めなのか読めなくなる。
        int rounded = static_cast<int>(std::lround(parsed));
        if (max > min) {
            rounded = std::clamp(rounded, min, max);
        }
        if (rounded == value) {
            return false;
        }
        value = rounded;
        return true;
    }

    const bool changed = ImGui::DragInt(id, &value, speed, min, max, fmt ? fmt : "%d",
                                        flags | ImGuiSliderFlags_NoInput);

    const ImGuiIO& io = ImGui::GetIO();
    const bool wantsTyping = ImGui::IsItemHovered() &&
        ((io.KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) ||
         ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
    if (wantsTyping) {
        ws.expressionEditId     = itemId;
        ws.expressionJustOpened = true;
        std::snprintf(ws.expressionBuffer, sizeof(ws.expressionBuffer), "%d", value);
    }
    return changed;
}

bool RangeField(const char* label, float& value, float min, float max, const char* fmt,
                const char* tooltip)
{
    if (!(label[0] == '#' && label[1] == '#')) {
        return property::Draw(label, [&](const char* id) { return RangeField(id, value, min, max, fmt, tooltip); });
    }
    ImGui::PushID(label);
    bool changed = false;
    bool hovered = false;

    const ImGuiStyle& style = ImGui::GetStyle();
    // 入力ボックス幅は「符号付き 4 桁 + 小数」がちょうど収まる実測値から取る: 固定 58px だと UI スケールを上げた途端に数字が切れて読めなくなるが、フォント実寸から求めればスケール設定に自動追従する。
    const float inputW = ImGui::CalcTextSize("-8888.888").x + style.FramePadding.x * 2.0f;
    const float total   = ImGui::CalcItemWidth();
    const float sliderW = total - inputW - style.ItemSpacing.x;
    const float dragSpeed = (max > min) ? (max - min) * 0.005f : 0.01f;
    if (sliderW < ImGui::GetFontSize() * 2.5f) {
        ImGui::SetNextItemWidth(total);
        changed = DragFloatExpr("##input", value, dragSpeed, min, max, fmt, ImGuiSliderFlags_AlwaysClamp);
        if (tooltip && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tooltip);
        }
        ImGui::PopID();
        return changed;
    }

    // ゲージ (バー)。数値は右の入力ボックスで表示するため、バー上の数値は消す ("")。
    ImGui::SetNextItemWidth(sliderW);
    if (ImGui::SliderFloat("##slider", &value, min, max, "")) {
        changed = true;
    }
    hovered |= ImGui::IsItemHovered();

    // 現在値までを淡いアクセントで塗り、「どれくらいか」を面で見せる (標準は掴み手だけ)。
    // Ctrl+Click で数値入力に切り替わっている間は塗らない (入力中の文字が隠れる)。
    if (max > min && !ImGui::TempInputIsActive(ImGui::GetItemID())) {
        const ImVec2 lo = ImGui::GetItemRectMin();
        const ImVec2 hi = ImGui::GetItemRectMax();
        const float t = std::clamp((value - min) / (max - min), 0.0f, 1.0f);
        if (t > 0.0f) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                lo, { lo.x + (hi.x - lo.x) * t, hi.y },
                EditorTheme::ColorU32(ThemeColor::Accent, 0.30f),
                style.FrameRounding,
                t >= 1.0f ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersLeft);
        }
    }

    // 数値入力ボックス: DragFloat を流用し、ダブルクリックで直接タイプ・ドラッグで微調整。
    // AlwaysClamp を付けるのは、Ctrl+Click のタイプ入力だけは既定で範囲外を通してしまい、
    // スライダーが端に張り付いたまま実値がずれる状態になるため。
    ImGui::SameLine(0.0f, style.ItemSpacing.x);
    ImGui::SetNextItemWidth(inputW);
    if (DragFloatExpr("##input", value, dragSpeed, min, max, fmt, ImGuiSliderFlags_AlwaysClamp)) {
        changed = true;
    }
    hovered |= ImGui::IsItemHovered();

    // スライダーと数値欄のどちらからも範囲の説明を読める。
    if (tooltip && tooltip[0] && hovered) {
        ImGui::SetTooltip("%s", tooltip);
    }

    ImGui::PopID();
    return changed;
}

bool RangeField(const char* label, int& value, int min, int max, const char* fmt,
                const char* tooltip)
{
    if (!(label[0] == '#' && label[1] == '#')) {
        return property::Draw(label, [&](const char* id) { return RangeField(id, value, min, max, fmt, tooltip); });
    }
    // 構成は float 版と同じ「塗り付きゲージ + 数値ボックス」。
    // 書式指定子は型と対なので、整数を float スライダーへ通すと "%d" が使えない。
    // 見た目の規則だけを共有し、型は分けて扱う。
    ImGui::PushID(label);
    bool changed = false;
    bool hovered = false;

    const ImGuiStyle& style = ImGui::GetStyle();
    const float inputW  = ImGui::CalcTextSize("-8888.888").x + style.FramePadding.x * 2.0f;
    const float total   = ImGui::CalcItemWidth();
    const float sliderW = total - inputW - style.ItemSpacing.x;
    const float span = static_cast<float>(max) - static_cast<float>(min);
    const float dragSpeed = std::max(1.0f, span * 0.005f);
    if (sliderW < ImGui::GetFontSize() * 2.5f) {
        ImGui::SetNextItemWidth(total);
        changed = DragIntExpr("##input", value, dragSpeed, min, max, fmt ? fmt : "%d", ImGuiSliderFlags_AlwaysClamp);
        if (tooltip && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tooltip);
        }
        ImGui::PopID();
        return changed;
    }

    ImGui::SetNextItemWidth(sliderW);
    if (ImGui::SliderInt("##slider", &value, min, max, "")) {
        changed = true;
    }
    hovered |= ImGui::IsItemHovered();

    if (max > min && !ImGui::TempInputIsActive(ImGui::GetItemID())) {
        const ImVec2 lo = ImGui::GetItemRectMin();
        const ImVec2 hi = ImGui::GetItemRectMax();
        const float t = std::clamp((static_cast<float>(value) - static_cast<float>(min)) / span, 0.0f, 1.0f);
        if (t > 0.0f) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                lo, { lo.x + (hi.x - lo.x) * t, hi.y },
                EditorTheme::ColorU32(ThemeColor::Accent, 0.30f),
                style.FrameRounding,
                t >= 1.0f ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersLeft);
        }
    }

    ImGui::SameLine(0.0f, style.ItemSpacing.x);
    ImGui::SetNextItemWidth(inputW);
    if (DragIntExpr("##input", value, dragSpeed, min, max, fmt ? fmt : "%d",
                    ImGuiSliderFlags_AlwaysClamp)) {
        changed = true;
    }
    hovered |= ImGui::IsItemHovered();

    if (tooltip && tooltip[0] && hovered) {
        ImGui::SetTooltip("%s", tooltip);
    }

    ImGui::PopID();
    return changed;
}

bool DragAxes(const char* id, float* values, int count,
              float speed, float min, float max, const char* fmt, unsigned mixedAxes,
              unsigned* changedAxes, unsigned disabledAxes, ImGuiSliderFlags flags)
{
    if (changedAxes) {
        *changedAxes = 0;
    }
    if (!values || count <= 0 || count > 4) {
        return false;
    }
    if (!(id[0] == '#' && id[1] == '#')) {
        return property::Draw(id, [&](const char* hidden) {
            return DragAxes(hidden, values, count, speed, min, max, fmt, mixedAxes, changedAxes, disabledAxes, flags);
        });
    }

    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    const float total = ImGui::CalcItemWidth();
    float letterWidth = 0.0f;
    for (int i = 0; i < count; ++i) {
        letterWidth = std::max(letterWidth, ImGui::CalcTextSize(AxisLetter(i)).x);
    }
    const float letterSlot = letterWidth + gap;
    const float inlineWidth = (total - gap * static_cast<float>(count - 1)) / static_cast<float>(count) - letterSlot;
    // 狭いペインでも色だけに頼らず、軸名を残す。
    const bool inlineAxes = inlineWidth >= ImGui::GetFontSize() * 3.25f;
    const float inputWidth = std::max(1.0f, inlineAxes ? inlineWidth : total - letterSlot);

    // Undo は軸個別の状態をグループ経由で見る。
    ImGui::BeginGroup();
    const float startX = ImGui::GetCursorPosX();
    ImGui::PushID(id);
    unsigned changes = 0;
    for (int i = 0; i < count; ++i) {
        if (i > 0 && inlineAxes) {
            ImGui::SameLine(0.0f, gap);
        } else if (i > 0) {
            ImGui::SetCursorPosX(startX);
        }

        const float slotX = ImGui::GetCursorPosX();
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, AxisMarkerColor(i));
        ImGui::TextUnformatted(AxisLetter(i));
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorPosX(slotX + letterSlot);

        char label[16];
        std::snprintf(label, sizeof(label), "##axis%d", i);
        const float axisSpeed = speed > 0.0f ? speed : AdaptiveDragSpeed(values[i]);
        const unsigned axis = 1u << i;
        const bool disabled = (disabledAxes & axis) != 0;
        ImGui::BeginDisabled(disabled);
        ImGui::SetNextItemWidth(inputWidth);
        if (DrawFloatExpression(label, values[i], axisSpeed, min, max, fmt, flags, (mixedAxes & axis) != 0)) {
            changes |= axis;
        }
        if (disabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", LOCT("This axis is controlled by its anchors."));
        }
        ImGui::EndDisabled();
    }
    ImGui::PopID();
    ImGui::EndGroup();
    if (changedAxes) {
        *changedAxes = changes;
    }
    return changes != 0;
}

bool DragScaleAxes(const char* id, math::Vector3& scale, bool& uniform, float speed)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float lockW = ImGui::GetFrameHeight();
    const float total = ImGui::CalcItemWidth();

    ImGui::PushID(id);

    ImGui::BeginGroup();
    const math::Vector3 before = scale;
    const bool wasLocked = uniform;
    float arr[3] = { scale.x, scale.y, scale.z };
    ImGui::SetNextItemWidth(std::max(1.0f, total - lockW - style.ItemSpacing.x));
    const bool edited = DragAxes("##xyz", arr, 3, speed, 0.0f, 0.0f, "%.3f", 0, nullptr, 0,
                                 ImGuiSliderFlags_AlignValueRight);
    ImGui::SameLine(0.0f, style.ItemSpacing.x);
    if (ImGui::GetContentRegionAvail().x < lockW) {
        ImGui::NewLine();
    }

    ImGui::PushStyleColor(ImGuiCol_Button,
        EditorTheme::Color(wasLocked ? ThemeColor::AccentSoft : ThemeColor::Field));
    const bool lockClicked = ImGui::Button("##uniform", { lockW, lockW });
    ImGui::PopStyleColor();

    DrawLockGlyph(ImGui::GetWindowDrawList(),
                  { (ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                    (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f },
                  lockW * 0.8f, wasLocked,
                  EditorTheme::ColorU32(wasLocked ? ThemeColor::Accent : ThemeColor::TextMuted));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(wasLocked
            ? LOCT("Uniform scale: ON\nDragging one axis keeps the others in proportion")
            : LOCT("Uniform scale: OFF\nEach axis is edited independently"));
    if (lockClicked) {
        uniform = !wasLocked;
    }

    ImGui::EndGroup();
    ImGui::PopID();

    if (!edited) {
        return false;
    }
    scale = { arr[0], arr[1], arr[2] };

    // リンク中は「動かした成分の変化率」を他成分へ掛けて比率を保つ: 差分を足す方式だと 0.1 と 10 が混ざったスケールで形が崩れるが比率なら形を保てる。before が 0 の成分は比率を作れないため等値コピーで代用する。
    if (wasLocked) {
        int movedAxis = -1;
        const float beforeArr[3] = { before.x, before.y, before.z };
        for (int i = 0; i < 3; ++i)
            if (arr[i] != beforeArr[i]) {
                movedAxis = i;
                break;
            }

        if (movedAxis >= 0) {
            const float from = beforeArr[movedAxis];
            const float to   = arr[movedAxis];
            float out[3] = { arr[0], arr[1], arr[2] };
            if (std::abs(from) > 1e-6f) {
                const float ratio = to / from;
                for (int i = 0; i < 3; ++i)
                    if (i != movedAxis) {
                        out[i] = beforeArr[i] * ratio;
                    }
            } else {
                for (int i = 0; i < 3; ++i) {
                    out[i] = to;
                }
            }
            scale = { out[0], out[1], out[2] };
        }
    }
    return true;
}

} // namespace fbzz::editor::widgets
