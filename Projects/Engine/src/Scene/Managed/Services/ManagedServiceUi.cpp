/// @file    ManagedServiceUi.cpp
/// @brief   UI コンポーネントとポインター操作のサービス経路。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "ManagedServiceRoutes.hpp"
#include "ManagedServiceSelectors.hpp"
#include "../Objects/ManagedObjectControls.hpp"

#include <Engine/Scene/Components/UI/UIButton.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Components/UI/UICanvasGroup.hpp>
#include <Engine/Scene/Components/UI/UIControls.hpp>
#include <Engine/Scene/Components/UI/UIImage.hpp>
#include <Engine/Scene/Components/UI/UIText.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/UI/ScriptUIProxy.hpp>
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace fbzz::scene::managed_detail {
namespace {

/// 1 種類の widget だけを操作する selector と、その Component の種類の対応。
struct UiWidgetBinding {
    UISelector selector;
    ManagedNativeComponentKind kind;
};

constexpr UiWidgetBinding kUiWidgetBindings[] = {
    // Button の selector。
    {UISelector::WAS_CLICKED, ManagedNativeComponentKind::UI_BUTTON},
    {UISelector::WAS_HOVER_ENTER, ManagedNativeComponentKind::UI_BUTTON},
    {UISelector::WAS_HOVER_EXIT, ManagedNativeComponentKind::UI_BUTTON},
    {UISelector::IS_HOVERED, ManagedNativeComponentKind::UI_BUTTON},
    {UISelector::IS_PRESSED, ManagedNativeComponentKind::UI_BUTTON},
    {UISelector::IS_INTERACTABLE, ManagedNativeComponentKind::UI_BUTTON},
    {UISelector::GET_BUTTON_PHASE, ManagedNativeComponentKind::UI_BUTTON},
    {UISelector::SET_BUTTON_INTERACTABLE, ManagedNativeComponentKind::UI_BUTTON},
    // Image の selector。
    {UISelector::IS_IMAGE_ENABLED, ManagedNativeComponentKind::UI_IMAGE},
    {UISelector::GET_IMAGE_FILL_AMOUNT, ManagedNativeComponentKind::UI_IMAGE},
    {UISelector::GET_IMAGE_COLOR, ManagedNativeComponentKind::UI_IMAGE},
    {UISelector::SET_IMAGE_COLOR, ManagedNativeComponentKind::UI_IMAGE},
    {UISelector::SET_IMAGE_SPRITE_RECT, ManagedNativeComponentKind::UI_IMAGE},
    {UISelector::SET_IMAGE_TEXTURE, ManagedNativeComponentKind::UI_IMAGE},
    {UISelector::SET_IMAGE_FILL_AMOUNT, ManagedNativeComponentKind::UI_IMAGE},
    {UISelector::SET_IMAGE_ENABLED, ManagedNativeComponentKind::UI_IMAGE},
    // Text の selector。
    {UISelector::IS_TEXT_ENABLED, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::GET_TEXT, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::GET_TEXT_COLOR, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::SET_TEXT, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::SET_TEXT_COLOR, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::SET_TEXT_ENABLED, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::SET_VISIBLE_CHARACTERS, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::GET_VISIBLE_CHARACTERS, ManagedNativeComponentKind::UI_TEXT},
    {UISelector::GET_CHARACTER_COUNT, ManagedNativeComponentKind::UI_TEXT},
    // Canvas の selector。
    {UISelector::SET_CANVAS_SORT_ORDER, ManagedNativeComponentKind::UI_CANVAS},
    {UISelector::GET_CANVAS_DEPTH_MODE, ManagedNativeComponentKind::UI_CANVAS},
    {UISelector::SET_CANVAS_DEPTH_MODE, ManagedNativeComponentKind::UI_CANVAS},
    {UISelector::GET_CANVAS_SURFACE_OFFSET, ManagedNativeComponentKind::UI_CANVAS},
    {UISelector::SET_CANVAS_SURFACE_OFFSET, ManagedNativeComponentKind::UI_CANVAS},
    // Slider の selector。
    {UISelector::GET_SLIDER_VALUE, ManagedNativeComponentKind::UI_SLIDER},
    {UISelector::SET_SLIDER_VALUE, ManagedNativeComponentKind::UI_SLIDER},
    {UISelector::WAS_SLIDER_CHANGED, ManagedNativeComponentKind::UI_SLIDER},
    {UISelector::SET_SLIDER_RANGE, ManagedNativeComponentKind::UI_SLIDER},
    {UISelector::SET_SLIDER_INTERACTABLE, ManagedNativeComponentKind::UI_SLIDER},
    // Toggle の selector。
    {UISelector::IS_TOGGLE_ON, ManagedNativeComponentKind::UI_TOGGLE},
    {UISelector::SET_TOGGLE_ON, ManagedNativeComponentKind::UI_TOGGLE},
    {UISelector::WAS_TOGGLE_CHANGED, ManagedNativeComponentKind::UI_TOGGLE},
    {UISelector::SET_TOGGLE_INTERACTABLE, ManagedNativeComponentKind::UI_TOGGLE},
    // ScrollView の selector。
    {UISelector::GET_SCROLL_POSITION, ManagedNativeComponentKind::UI_SCROLL_VIEW},
    {UISelector::SET_SCROLL_POSITION, ManagedNativeComponentKind::UI_SCROLL_VIEW},
    {UISelector::SET_SCROLL_CONTENT_SIZE, ManagedNativeComponentKind::UI_SCROLL_VIEW},
    {UISelector::WAS_SCROLL_CHANGED, ManagedNativeComponentKind::UI_SCROLL_VIEW},
    // InputField の selector。
    {UISelector::GET_FIELD_TEXT, ManagedNativeComponentKind::UI_TEXT_FIELD},
    {UISelector::SET_FIELD_TEXT, ManagedNativeComponentKind::UI_TEXT_FIELD},
    {UISelector::WAS_FIELD_CHANGED, ManagedNativeComponentKind::UI_TEXT_FIELD},
    {UISelector::WAS_SUBMITTED, ManagedNativeComponentKind::UI_TEXT_FIELD},
    {UISelector::IS_FIELD_FOCUSED, ManagedNativeComponentKind::UI_TEXT_FIELD},
    {UISelector::SET_FIELD_FOCUSED, ManagedNativeComponentKind::UI_TEXT_FIELD},
    // CanvasGroup の selector。
    {UISelector::GET_GROUP_ALPHA, ManagedNativeComponentKind::UI_CANVAS_GROUP},
    {UISelector::SET_GROUP_ALPHA, ManagedNativeComponentKind::UI_CANVAS_GROUP},
    {UISelector::SET_GROUP_INTERACTABLE, ManagedNativeComponentKind::UI_CANVAS_GROUP},
    {UISelector::SET_GROUP_BLOCKS_RAYCASTS, ManagedNativeComponentKind::UI_CANVAS_GROUP},
    // ドラッグ元 の selector。
    {UISelector::IS_DRAGGING, ManagedNativeComponentKind::UI_DRAGGABLE},
    {UISelector::WAS_DROPPED, ManagedNativeComponentKind::UI_DRAGGABLE},
    {UISelector::GET_DROP_TARGET, ManagedNativeComponentKind::UI_DRAGGABLE},
    // ドロップ先 の selector。
    {UISelector::WAS_RECEIVED, ManagedNativeComponentKind::UI_DROP_TARGET},
    {UISelector::GET_RECEIVED_FROM, ManagedNativeComponentKind::UI_DROP_TARGET},
    {UISelector::GET_RECEIVED_PAYLOAD, ManagedNativeComponentKind::UI_DROP_TARGET},
    {UISelector::IS_DROP_HOVERED, ManagedNativeComponentKind::UI_DROP_TARGET},
};

/// @brief selector が操作する 1 種類の widget の Component の種類を返す。
/// @param[in] selector UI サービスの selector。
/// @return 1 種類の widget だけを操作する selector はその種類、それ以外は 0。
uint32_t WidgetKindOf(UISelector selector)
{
    for (const UiWidgetBinding& binding : kUiWidgetBindings) {
        if (binding.selector == selector) {
            return static_cast<uint32_t>(binding.kind);
        }
    }
    return 0;
}

/// @brief 指定した種類の widget の Component が、対象に付いているかを返す。
/// @param[in] target 対象のオブジェクト。
/// @param[in] kind widget の Component の種類 (UI_BUTTON など)。
/// @return 付いていれば true。
bool HasWidgetKind(GameObject& target, ManagedNativeComponentKind kind)
{
    switch (kind) {
    case ManagedNativeComponentKind::UI_BUTTON:
        return target.GetComponent<UIButton>() != nullptr;
    case ManagedNativeComponentKind::UI_IMAGE:
        return target.GetComponent<UIImage>() != nullptr;
    case ManagedNativeComponentKind::UI_TEXT:
        return target.GetComponent<UIText>() != nullptr;
    case ManagedNativeComponentKind::UI_CANVAS:
        return target.GetComponent<UICanvas>() != nullptr;
    case ManagedNativeComponentKind::UI_SLIDER:
        return target.GetComponent<UISlider>() != nullptr;
    case ManagedNativeComponentKind::UI_TOGGLE:
        return target.GetComponent<UIToggle>() != nullptr;
    case ManagedNativeComponentKind::UI_SCROLL_VIEW:
        return target.GetComponent<UIScrollView>() != nullptr;
    case ManagedNativeComponentKind::UI_TEXT_FIELD:
        return target.GetComponent<UIInputField>() != nullptr;
    case ManagedNativeComponentKind::UI_CANVAS_GROUP:
        return target.GetComponent<UICanvasGroup>() != nullptr;
    case ManagedNativeComponentKind::UI_DRAGGABLE:
        return target.GetComponent<UIDragSource>() != nullptr;
    case ManagedNativeComponentKind::UI_DROP_TARGET:
        return target.GetComponent<UIDropTarget>() != nullptr;
    default:
        return false;
    }
}

/// @brief selector が操作する widget の Component が、対象に付いているかを返す。
/// @param[in] target 対象のオブジェクト。
/// @param[in] selector UI サービスの selector。
/// @return 付いていれば true。特定の widget に結び付かない selector は、どれかの widget が付いていれば true。
bool HasWidgetFor(GameObject& target, UISelector selector)
{
    const uint32_t kind = WidgetKindOf(selector);
    if (kind) {
        return HasWidgetKind(target, static_cast<ManagedNativeComponentKind>(kind));
    }
    constexpr ManagedNativeComponentKind WIDGET_KINDS[] = {ManagedNativeComponentKind::UI_BUTTON, ManagedNativeComponentKind::UI_IMAGE,
        ManagedNativeComponentKind::UI_TEXT, ManagedNativeComponentKind::UI_CANVAS, ManagedNativeComponentKind::UI_SLIDER,
        ManagedNativeComponentKind::UI_TOGGLE, ManagedNativeComponentKind::UI_SCROLL_VIEW, ManagedNativeComponentKind::UI_TEXT_FIELD,
        ManagedNativeComponentKind::UI_CANVAS_GROUP, ManagedNativeComponentKind::UI_DRAGGABLE, ManagedNativeComponentKind::UI_DROP_TARGET};
    // どの widget にも結び付かない selector は、どれかの widget が付いていれば通す。
    return std::any_of(std::begin(WIDGET_KINDS), std::end(WIDGET_KINDS), [&](ManagedNativeComponentKind each) { return HasWidgetKind(target, each); });
}

/// @brief 親をたどって最初に見つかる UICanvas が、削除予約中かどうかを返す。
/// @param[in] scene 対象の Scene。
/// @param[in] target たどり始めるオブジェクト。
/// @return 最初の UICanvas が削除予約中なら true。UICanvas が無ければ false。
bool IsOwningCanvasPendingRemoval(Scene& scene, GameObject& target)
{
    size_t depth = 0;
    for (GameObject* current = &target; current && depth < scene.EntitySlotCount(); current = current->GetParent(), ++depth) {
        if (current->GetComponent<UICanvas>()) {
            return ManagedObjectControls::IsPendingComponentRemoval(*current, static_cast<uint32_t>(ManagedNativeComponentKind::UI_CANVAS));
        }
    }
    return false;
}

/// @brief 複数の widget のどれかが削除予約中かどうかを返す。
/// @param[in] target 対象のオブジェクト。
/// @param[in] kinds 調べる Component の種類。
/// @return どれかが削除予約中なら true。
bool IsAnyWidgetPendingRemoval(GameObject& target, std::initializer_list<ManagedNativeComponentKind> kinds)
{
    return std::any_of(kinds.begin(), kinds.end(), [&target](ManagedNativeComponentKind kind) {
        return ManagedObjectControls::IsPendingComponentRemoval(target, static_cast<uint32_t>(kind));
    });
}

/// UI サービス 1 回分の実行文脈。表の各項目が使う入出力と Proxy を束ねる。
struct UiCall {
    ScriptUIProxy proxy;
    GameObject& target;
    const ManagedServiceArguments& arguments;
    ManagedServiceResult& output;

    GameObject* Self() const { return &target; }
    const std::string& Text(std::size_t index) const { return arguments.text[index]; }
    float Value(std::size_t index) const { return arguments.values[index]; }
    int64_t Integer() const { return arguments.integer; }
    math::Vector2 Vec2() const { return math::Vector2{arguments.values[0], arguments.values[1]}; }
    math::Vector4 Vec4() const { return math::Vector4{arguments.values[0], arguments.values[1], arguments.values[2], arguments.values[3]}; }
    void OutFloat(float value) { output.values = {value}; }
    template<class T>
    void OutInt(T value) { output.integer = static_cast<int64_t>(value); }
    template<class T>
    void OutText(T&& value) { output.text.emplace_back(std::forward<T>(value)); }
    template<class Vec>
    void OutVec(const Vec& value)
    {
        output.values.clear();
        output.values.push_back(value.x);
        output.values.push_back(value.y);
        if constexpr (requires { value.z; }) {
            output.values.push_back(value.z);
        }
        if constexpr (requires { value.w; }) {
            output.values.push_back(value.w);
        }
    }
};

/// 整数引数の検証方式。PLAIN は整数 0 を要求し、INT は int に収まる値、BOOL は 0 か 1 を受ける。
enum class UiArgs : uint8_t { PLAIN, INT, BOOL };

/// selector ごとの引数の形と処理。flags は読み取りなら 1、書き込みなら 0 (INT / BOOL は常に 0)。
struct UiEntry {
    UISelector selector;
    UiArgs args;
    uint32_t flags;
    uint8_t floatCount;
    uint8_t stringCount;
    void (*run)(UiCall&);
};

/// 引数の形が合うだけで実行できる selector の表。形の検証と実行は RunUiEntry が行う。
constexpr UiEntry kUiEntries[] = {
    // Button・Image・Text・ポインターの状態を 1 つの整数で返す問い合わせ。
    {UISelector::WAS_CLICKED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasClicked()); }},
    {UISelector::WAS_HOVER_ENTER, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasHoverEnter()); }},
    {UISelector::WAS_HOVER_EXIT, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasHoverExit()); }},
    {UISelector::IS_HOVERED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsHovered()); }},
    {UISelector::IS_PRESSED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsPressed()); }},
    {UISelector::IS_INTERACTABLE, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsInteractable()); }},
    {UISelector::IS_IMAGE_ENABLED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsImageEnabled()); }},
    {UISelector::IS_TEXT_ENABLED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsTextEnabled()); }},
    {UISelector::IS_POINTER_OVERRIDDEN, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsPointerOverridden()); }},
    {UISelector::IS_POINTER_OVER_UI, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsPointerOverUI()); }},
    {UISelector::GET_BUTTON_PHASE, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.GetButtonPhase()); }},
    // Canvas 上のマウス位置、Image と Text の色や値、フォーカスを返す問い合わせ。
    {UISelector::GET_CANVAS_MOUSE_POSITION, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutVec(c.proxy.GetCanvasMousePosition()); }},
    {UISelector::GET_IMAGE_FILL_AMOUNT, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutFloat(c.proxy.GetImageFillAmount()); }},
    {UISelector::GET_IMAGE_COLOR, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutVec(c.proxy.GetImageColor()); }},
    {UISelector::GET_TEXT, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutText(c.proxy.GetText()); }},
    {UISelector::GET_TEXT_COLOR, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutVec(c.proxy.GetTextColor()); }},
    {UISelector::GET_FOCUS, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.output.object = c.proxy.GetFocus(); }},
    // Button・Image・Text・Canvas の基本設定を書き換える。
    {UISelector::SET_BUTTON_INTERACTABLE, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetButtonInteractable(c.Integer() != 0); }},
    {UISelector::SET_IMAGE_COLOR, UiArgs::PLAIN, 0u, 4, 0, [](UiCall& c) { c.proxy.SetImageColor(c.Vec4()); }},
    {UISelector::SET_TEXT, UiArgs::PLAIN, 0u, 0, 1, [](UiCall& c) { c.proxy.SetText(c.Text(0)); }},
    {UISelector::SET_TEXT_COLOR, UiArgs::PLAIN, 0u, 4, 0, [](UiCall& c) { c.proxy.SetTextColor(c.Vec4()); }},
    {UISelector::SET_CANVAS_SORT_ORDER, UiArgs::INT, 0u, 0, 0, [](UiCall& c) { c.proxy.SetCanvasSortOrder(static_cast<int>(c.Integer())); }},
    // ポインター入力の上書きと解除。
    {UISelector::SET_POINTER, UiArgs::BOOL, 0u, 2, 0, [](UiCall& c) { c.proxy.SetPointer(c.Vec2(), c.Integer() != 0); }},
    {UISelector::CLEAR_POINTER, UiArgs::PLAIN, 0u, 0, 0, [](UiCall& c) { c.proxy.ClearPointer(); }},
    // Image と Text の表示を書き換える。
    {UISelector::SET_IMAGE_SPRITE_RECT, UiArgs::PLAIN, 0u, 6, 0, [](UiCall& c) { c.proxy.SetImageSpriteRect(c.Value(0), c.Value(1), c.Value(2), c.Value(3), c.Value(4), c.Value(5)); }},
    {UISelector::SET_IMAGE_TEXTURE, UiArgs::PLAIN, 0u, 0, 1, [](UiCall& c) { c.proxy.SetImageTexture(c.Text(0)); }},
    {UISelector::SET_IMAGE_FILL_AMOUNT, UiArgs::PLAIN, 0u, 1, 0, [](UiCall& c) { c.proxy.SetImageFillAmount(c.Value(0)); }},
    {UISelector::SET_IMAGE_ENABLED, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetImageEnabled(c.Self(), c.Integer() != 0); }},
    {UISelector::SET_TEXT_ENABLED, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetTextEnabled(c.Self(), c.Integer() != 0); }},
    // Slider の値・範囲・操作可否。
    {UISelector::GET_SLIDER_VALUE, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutFloat(c.proxy.GetSliderValue(c.Self())); }},
    {UISelector::SET_SLIDER_VALUE, UiArgs::PLAIN, 0u, 1, 0, [](UiCall& c) { c.proxy.SetSliderValue(c.Self(), c.Value(0)); }},
    {UISelector::WAS_SLIDER_CHANGED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasSliderChanged(c.Self())); }},
    {UISelector::SET_SLIDER_RANGE, UiArgs::PLAIN, 0u, 2, 0, [](UiCall& c) { c.proxy.SetSliderRange(c.Self(), c.Value(0), c.Value(1)); }},
    {UISelector::SET_SLIDER_INTERACTABLE, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetSliderInteractable(c.Self(), c.Integer() != 0); }},
    // Toggle の状態と操作可否。
    {UISelector::IS_TOGGLE_ON, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsToggleOn(c.Self())); }},
    {UISelector::SET_TOGGLE_ON, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetToggleOn(c.Self(), c.Integer() != 0); }},
    {UISelector::WAS_TOGGLE_CHANGED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasToggleChanged(c.Self())); }},
    {UISelector::SET_TOGGLE_INTERACTABLE, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetToggleInteractable(c.Self(), c.Integer() != 0); }},
    // ScrollView のスクロール位置と内容の大きさ。
    {UISelector::GET_SCROLL_POSITION, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutVec(c.proxy.GetScrollPosition(c.Self())); }},
    {UISelector::SET_SCROLL_POSITION, UiArgs::PLAIN, 0u, 2, 0, [](UiCall& c) { c.proxy.SetScrollPosition(c.Self(), c.Vec2()); }},
    {UISelector::SET_SCROLL_CONTENT_SIZE, UiArgs::PLAIN, 0u, 2, 0, [](UiCall& c) { c.proxy.SetScrollContentSize(c.Self(), c.Vec2()); }},
    {UISelector::WAS_SCROLL_CHANGED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasScrollChanged(c.Self())); }},
    // InputField の文字列・確定・フォーカス。
    {UISelector::GET_FIELD_TEXT, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutText(c.proxy.GetFieldText(c.Self())); }},
    {UISelector::SET_FIELD_TEXT, UiArgs::PLAIN, 0u, 0, 1, [](UiCall& c) { c.proxy.SetFieldText(c.Self(), c.Text(0)); }},
    {UISelector::WAS_FIELD_CHANGED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasFieldChanged(c.Self())); }},
    {UISelector::WAS_SUBMITTED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasSubmitted(c.Self())); }},
    {UISelector::IS_FIELD_FOCUSED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsFieldFocused(c.Self())); }},
    {UISelector::SET_FIELD_FOCUSED, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetFieldFocused(c.Self(), c.Integer() != 0); }},
    // CanvasGroup の透明度・操作可否・レイキャスト遮断。
    {UISelector::GET_GROUP_ALPHA, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutFloat(c.proxy.GetGroupAlpha(c.Self())); }},
    {UISelector::SET_GROUP_ALPHA, UiArgs::PLAIN, 0u, 1, 0, [](UiCall& c) { c.proxy.SetGroupAlpha(c.Self(), c.Value(0)); }},
    {UISelector::SET_GROUP_INTERACTABLE, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetGroupInteractable(c.Self(), c.Integer() != 0); }},
    {UISelector::SET_GROUP_BLOCKS_RAYCASTS, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.proxy.SetGroupBlocksRaycasts(c.Self(), c.Integer() != 0); }},
    // キーボード・パッドのフォーカス操作。
    {UISelector::SET_FOCUS, UiArgs::PLAIN, 0u, 0, 0, [](UiCall& c) { c.proxy.SetFocus(c.Self()); }},
    {UISelector::IS_FOCUSED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsFocused(c.Self())); }},
    {UISelector::CLEAR_FOCUS, UiArgs::PLAIN, 0u, 0, 0, [](UiCall& c) { c.proxy.ClearFocus(c.Self()); }},
    // ドラッグ元の状態。
    {UISelector::IS_DRAGGING, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsDragging(c.Self())); }},
    {UISelector::WAS_DROPPED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasDropped(c.Self())); }},
    {UISelector::GET_DROP_TARGET, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.output.object = c.proxy.GetDropTarget(c.Self()); }},
    // ドロップ先が受け取った内容と、ドロップ中の強調状態。
    {UISelector::WAS_RECEIVED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.WasReceived(c.Self())); }},
    {UISelector::GET_RECEIVED_FROM, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.output.object = c.proxy.GetReceivedFrom(c.Self()); }},
    {UISelector::GET_RECEIVED_PAYLOAD, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutText(c.proxy.GetReceivedPayload(c.Self())); }},
    {UISelector::IS_DROP_HOVERED, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.IsDropHovered(c.Self())); }},
    // Text の表示文字数 (タイプライター表示)。
    {UISelector::SET_VISIBLE_CHARACTERS, UiArgs::INT, 0u, 0, 0, [](UiCall& c) { c.proxy.SetVisibleCharacters(c.Self(), static_cast<int>(c.Integer())); }},
    {UISelector::GET_VISIBLE_CHARACTERS, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.GetVisibleCharacters(c.Self())); }},
    {UISelector::GET_CHARACTER_COUNT, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.proxy.GetCharacterCount(c.Self())); }},
    // Image と Text へのマテリアル上書きの設定・解除・確認。
    {UISelector::SET_MATERIAL, UiArgs::PLAIN, 0u, 0, 1, [](UiCall& c) { c.proxy.SetMaterial(c.Self(), c.Text(0)); }},
    {UISelector::SET_MATERIAL_FLOAT, UiArgs::PLAIN, 0u, 1, 1, [](UiCall& c) { c.proxy.SetMaterialFloat(c.Self(), c.Text(0), c.Value(0)); }},
    {UISelector::SET_MATERIAL_VECTOR2, UiArgs::PLAIN, 0u, 2, 1, [](UiCall& c) { c.proxy.SetMaterialVector2(c.Self(), c.Text(0), c.Value(0), c.Value(1)); }},
    {UISelector::SET_MATERIAL_VECTOR4, UiArgs::PLAIN, 0u, 4, 1, [](UiCall& c) { c.proxy.SetMaterialVector4(c.Self(), c.Text(0), c.Vec4()); }},
    {UISelector::SET_MATERIAL_COLOR, UiArgs::PLAIN, 0u, 4, 1, [](UiCall& c) { c.proxy.SetMaterialColor(c.Self(), c.Text(0), c.Vec4()); }},
    {UISelector::SET_MATERIAL_TEXTURE, UiArgs::PLAIN, 0u, 0, 2, [](UiCall& c) { c.proxy.SetMaterialTexture(c.Self(), c.Text(0), c.Text(1)); }},
    {UISelector::CLEAR_MATERIAL_OVERRIDE, UiArgs::PLAIN, 0u, 0, 1, [](UiCall& c) { c.proxy.ClearMaterialOverride(c.Self(), c.Text(0)); }},
    {UISelector::CLEAR_MATERIAL_OVERRIDES, UiArgs::PLAIN, 0u, 0, 0, [](UiCall& c) { c.proxy.ClearMaterialOverrides(c.Self()); }},
    {UISelector::HAS_MATERIAL_OVERRIDE, UiArgs::PLAIN, 1u, 0, 1, [](UiCall& c) { c.OutInt(c.proxy.HasMaterialOverride(c.Self(), c.Text(0))); }},
    // 子の検索と Canvas の寸法・深度モード・表面オフセット。
    {UISelector::FIND_CHILD, UiArgs::PLAIN, 1u, 0, 1, [](UiCall& c) { c.output.object = c.proxy.Find(c.Self(), c.Text(0)); }},
    {UISelector::TRY_GET_CANVAS_SIZE, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) {
        math::Vector2 size;
        c.OutInt(c.proxy.TryGetCanvasSize(size, c.Self()) ? 1 : 0);
        if (c.output.integer) {
            c.OutVec(size);
        }
    }},
    {UISelector::GET_CANVAS_DEPTH_MODE, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutInt(c.target.GetComponent<UICanvas>()->depthMode); }},
    {UISelector::SET_CANVAS_DEPTH_MODE, UiArgs::BOOL, 0u, 0, 0, [](UiCall& c) { c.target.GetComponent<UICanvas>()->depthMode = static_cast<UICanvasDepthMode>(c.Integer()); }},
    {UISelector::GET_CANVAS_SURFACE_OFFSET, UiArgs::PLAIN, 1u, 0, 0, [](UiCall& c) { c.OutFloat(c.target.GetComponent<UICanvas>()->surfaceOffset); }},
};

/// 表の 1 項目について、整数引数の検証方式に合わせて引数の形を確かめてから実行する。
ManagedBridgeStatus RunUiEntry(const UiEntry& entry, UiCall& call, const ManagedBridgeRequest& request)
{
    const auto action = [&] { entry.run(call); };
    if (entry.args == UiArgs::INT) {
        return RunWithIntArgument(request, call.arguments, entry.floatCount, entry.stringCount, action);
    }
    if (entry.args == UiArgs::BOOL) {
        return RunWithBoolArgument(request, call.arguments, entry.floatCount, entry.stringCount, action);
    }
    return RunWithArguments(request, call.arguments, entry.flags, entry.floatCount, entry.stringCount, action);
}

/// Canvas の表面オフセットを設定する。形が合い、値が有限で -1 から 1 のときだけ書き込む。
ManagedBridgeStatus RunSetCanvasSurfaceOffset(UiCall& call, const ManagedBridgeRequest& request)
{
    if (!MatchesServiceArguments(request, call.arguments, 0u, 1, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const float offset = call.Value(0);
    if (!std::isfinite(offset) || offset < -1.0f || offset > 1.0f) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    call.target.GetComponent<UICanvas>()->surfaceOffset = offset;
    return ManagedBridgeStatus::OK;
}

} // namespace


ManagedBridgeStatus RunManagedUiService(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    // selector に対応する widget が対象に付いていなければ NOT_FOUND を返す。
    const auto selector = static_cast<UISelector>(request.index);
    if (!HasWidgetFor(target, selector)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    UiCall call{ScriptProxyFor<ScriptUIProxy>(view), target, arguments, output};
    for (const UiEntry& entry : kUiEntries) {
        if (entry.selector == selector) {
            return RunUiEntry(entry, call, request);
        }
    }
    if (selector == UISelector::SET_CANVAS_SURFACE_OFFSET) {
        return RunSetCanvasSurfaceOffset(call, request);
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}

/// @brief UI の selector が操作する widget の Component (または所属する UICanvas) が削除予約中かどうかを返す。
/// @param[in] scene 対象の Scene。
/// @param[in] target 対象のオブジェクト。
/// @param[in] selectorNumber C# から届いた UI サービスの素の selector 番号。
/// @return 削除予約中で、対象を NOT_FOUND として扱うべきなら true。
bool IsManagedUiServicePendingRemoval(Scene& scene, GameObject& target, uint32_t selectorNumber)
{
    const auto selector = static_cast<UISelector>(selectorNumber);
    // 1 種類の widget だけを操作する selector は、その Component の削除予約だけを見る。
    const uint32_t kind = selector == UISelector::SET_CANVAS_SORT_ORDER ? 0u : WidgetKindOf(selector);
    if (kind) {
        return ManagedObjectControls::IsPendingComponentRemoval(target, kind);
    }
    // 複数の widget にまたがる selector は、対象になり得る widget のどれかが削除予約中かを見る。
    switch (selector) {
    case UISelector::SET_MATERIAL:
    case UISelector::SET_MATERIAL_FLOAT:
    case UISelector::SET_MATERIAL_VECTOR2:
    case UISelector::SET_MATERIAL_VECTOR4:
    case UISelector::SET_MATERIAL_COLOR:
    case UISelector::SET_MATERIAL_TEXTURE:
    case UISelector::CLEAR_MATERIAL_OVERRIDE:
    case UISelector::CLEAR_MATERIAL_OVERRIDES:
    case UISelector::HAS_MATERIAL_OVERRIDE:
        return IsAnyWidgetPendingRemoval(target, {ManagedNativeComponentKind::UI_TEXT, ManagedNativeComponentKind::UI_IMAGE});
    case UISelector::SET_FOCUS:
    case UISelector::IS_FOCUSED:
    case UISelector::CLEAR_FOCUS:
        return IsAnyWidgetPendingRemoval(target, {ManagedNativeComponentKind::UI_BUTTON, ManagedNativeComponentKind::UI_SLIDER,
            ManagedNativeComponentKind::UI_TOGGLE, ManagedNativeComponentKind::UI_TEXT_FIELD});
    case UISelector::GET_CANVAS_MOUSE_POSITION:
    case UISelector::SET_CANVAS_SORT_ORDER:
    case UISelector::TRY_GET_CANVAS_SIZE:
        return IsOwningCanvasPendingRemoval(scene, target);
    default:
        return false;
    }
}

}
