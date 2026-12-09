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

/// @brief selector が操作する widget の Component が、対象に付いているかを返す。
/// @param[in] target 対象のオブジェクト。
/// @param[in] selector UI サービスの selector。
/// @return 付いていれば true。特定の widget に結び付かない selector は、どれかの widget が付いていれば true。
bool HasWidgetFor(GameObject& target, UISelector selector)
{
    switch (selector) {
    // Button の selector。
    case UISelector::WAS_CLICKED:
    case UISelector::WAS_HOVER_ENTER:
    case UISelector::WAS_HOVER_EXIT:
    case UISelector::IS_HOVERED:
    case UISelector::IS_PRESSED:
    case UISelector::IS_INTERACTABLE:
    case UISelector::GET_BUTTON_PHASE:
    case UISelector::SET_BUTTON_INTERACTABLE:
        return target.GetComponent<UIButton>() != nullptr;
    // Image の selector。
    case UISelector::IS_IMAGE_ENABLED:
    case UISelector::GET_IMAGE_FILL_AMOUNT:
    case UISelector::GET_IMAGE_COLOR:
    case UISelector::SET_IMAGE_COLOR:
    case UISelector::SET_IMAGE_SPRITE_RECT:
    case UISelector::SET_IMAGE_TEXTURE:
    case UISelector::SET_IMAGE_FILL_AMOUNT:
    case UISelector::SET_IMAGE_ENABLED:
        return target.GetComponent<UIImage>() != nullptr;
    // Text の selector。
    case UISelector::IS_TEXT_ENABLED:
    case UISelector::GET_TEXT:
    case UISelector::GET_TEXT_COLOR:
    case UISelector::SET_TEXT:
    case UISelector::SET_TEXT_COLOR:
    case UISelector::SET_TEXT_ENABLED:
    case UISelector::SET_VISIBLE_CHARACTERS:
    case UISelector::GET_VISIBLE_CHARACTERS:
    case UISelector::GET_CHARACTER_COUNT:
        return target.GetComponent<UIText>() != nullptr;
    // Canvas の selector。
    case UISelector::SET_CANVAS_SORT_ORDER:
    case UISelector::GET_CANVAS_DEPTH_MODE:
    case UISelector::SET_CANVAS_DEPTH_MODE:
    case UISelector::GET_CANVAS_SURFACE_OFFSET:
    case UISelector::SET_CANVAS_SURFACE_OFFSET:
        return target.GetComponent<UICanvas>() != nullptr;
    // Slider の selector。
    case UISelector::GET_SLIDER_VALUE:
    case UISelector::SET_SLIDER_VALUE:
    case UISelector::WAS_SLIDER_CHANGED:
    case UISelector::SET_SLIDER_RANGE:
    case UISelector::SET_SLIDER_INTERACTABLE:
        return target.GetComponent<UISlider>() != nullptr;
    // Toggle の selector。
    case UISelector::IS_TOGGLE_ON:
    case UISelector::SET_TOGGLE_ON:
    case UISelector::WAS_TOGGLE_CHANGED:
    case UISelector::SET_TOGGLE_INTERACTABLE:
        return target.GetComponent<UIToggle>() != nullptr;
    // ScrollView の selector。
    case UISelector::GET_SCROLL_POSITION:
    case UISelector::SET_SCROLL_POSITION:
    case UISelector::SET_SCROLL_CONTENT_SIZE:
    case UISelector::WAS_SCROLL_CHANGED:
        return target.GetComponent<UIScrollView>() != nullptr;
    // InputField の selector。
    case UISelector::GET_FIELD_TEXT:
    case UISelector::SET_FIELD_TEXT:
    case UISelector::WAS_FIELD_CHANGED:
    case UISelector::WAS_SUBMITTED:
    case UISelector::IS_FIELD_FOCUSED:
    case UISelector::SET_FIELD_FOCUSED:
        return target.GetComponent<UIInputField>() != nullptr;
    // CanvasGroup の selector。
    case UISelector::GET_GROUP_ALPHA:
    case UISelector::SET_GROUP_ALPHA:
    case UISelector::SET_GROUP_INTERACTABLE:
    case UISelector::SET_GROUP_BLOCKS_RAYCASTS:
        return target.GetComponent<UICanvasGroup>() != nullptr;
    // ドラッグ元の selector。
    case UISelector::IS_DRAGGING:
    case UISelector::WAS_DROPPED:
    case UISelector::GET_DROP_TARGET:
        return target.GetComponent<UIDragSource>() != nullptr;
    // ドロップ先の selector。
    case UISelector::WAS_RECEIVED:
    case UISelector::GET_RECEIVED_FROM:
    case UISelector::GET_RECEIVED_PAYLOAD:
    case UISelector::IS_DROP_HOVERED:
        return target.GetComponent<UIDropTarget>() != nullptr;
    // どの widget にも結び付かない selector は、どれかの widget が付いていれば通す。
    default:
        return target.GetComponent<UIButton>() || target.GetComponent<UIImage>() || target.GetComponent<UIText>()
            || target.GetComponent<UICanvas>() || target.GetComponent<UISlider>() || target.GetComponent<UIToggle>()
            || target.GetComponent<UIScrollView>() || target.GetComponent<UIInputField>() || target.GetComponent<UICanvasGroup>()
            || target.GetComponent<UIDragSource>() || target.GetComponent<UIDropTarget>();
    }
}

/// @brief selector が操作する widget の Component の種類を返す。
/// @param[in] selector UI サービスの selector。
/// @return 1 種類の widget だけを操作する selector はその種類、それ以外は 0。
uint32_t SingleWidgetKind(UISelector selector)
{
    switch (selector) {
    case UISelector::WAS_CLICKED:
    case UISelector::WAS_HOVER_ENTER:
    case UISelector::WAS_HOVER_EXIT:
    case UISelector::IS_HOVERED:
    case UISelector::IS_PRESSED:
    case UISelector::IS_INTERACTABLE:
    case UISelector::GET_BUTTON_PHASE:
    case UISelector::SET_BUTTON_INTERACTABLE:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_BUTTON);
    case UISelector::IS_IMAGE_ENABLED:
    case UISelector::GET_IMAGE_FILL_AMOUNT:
    case UISelector::GET_IMAGE_COLOR:
    case UISelector::SET_IMAGE_COLOR:
    case UISelector::SET_IMAGE_SPRITE_RECT:
    case UISelector::SET_IMAGE_TEXTURE:
    case UISelector::SET_IMAGE_FILL_AMOUNT:
    case UISelector::SET_IMAGE_ENABLED:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_IMAGE);
    case UISelector::IS_TEXT_ENABLED:
    case UISelector::GET_TEXT:
    case UISelector::GET_TEXT_COLOR:
    case UISelector::SET_TEXT:
    case UISelector::SET_TEXT_COLOR:
    case UISelector::SET_TEXT_ENABLED:
    case UISelector::SET_VISIBLE_CHARACTERS:
    case UISelector::GET_VISIBLE_CHARACTERS:
    case UISelector::GET_CHARACTER_COUNT:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_TEXT);
    case UISelector::GET_CANVAS_DEPTH_MODE:
    case UISelector::SET_CANVAS_DEPTH_MODE:
    case UISelector::GET_CANVAS_SURFACE_OFFSET:
    case UISelector::SET_CANVAS_SURFACE_OFFSET:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_CANVAS);
    case UISelector::GET_SLIDER_VALUE:
    case UISelector::SET_SLIDER_VALUE:
    case UISelector::WAS_SLIDER_CHANGED:
    case UISelector::SET_SLIDER_RANGE:
    case UISelector::SET_SLIDER_INTERACTABLE:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_SLIDER);
    case UISelector::IS_TOGGLE_ON:
    case UISelector::SET_TOGGLE_ON:
    case UISelector::WAS_TOGGLE_CHANGED:
    case UISelector::SET_TOGGLE_INTERACTABLE:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_TOGGLE);
    case UISelector::GET_SCROLL_POSITION:
    case UISelector::SET_SCROLL_POSITION:
    case UISelector::SET_SCROLL_CONTENT_SIZE:
    case UISelector::WAS_SCROLL_CHANGED:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_SCROLL_VIEW);
    case UISelector::GET_FIELD_TEXT:
    case UISelector::SET_FIELD_TEXT:
    case UISelector::WAS_FIELD_CHANGED:
    case UISelector::WAS_SUBMITTED:
    case UISelector::IS_FIELD_FOCUSED:
    case UISelector::SET_FIELD_FOCUSED:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_TEXT_FIELD);
    case UISelector::GET_GROUP_ALPHA:
    case UISelector::SET_GROUP_ALPHA:
    case UISelector::SET_GROUP_INTERACTABLE:
    case UISelector::SET_GROUP_BLOCKS_RAYCASTS:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_CANVAS_GROUP);
    case UISelector::IS_DRAGGING:
    case UISelector::WAS_DROPPED:
    case UISelector::GET_DROP_TARGET:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_DRAGGABLE);
    case UISelector::WAS_RECEIVED:
    case UISelector::GET_RECEIVED_FROM:
    case UISelector::GET_RECEIVED_PAYLOAD:
    case UISelector::IS_DROP_HOVERED:
        return static_cast<uint32_t>(ManagedNativeComponentKind::UI_DROP_TARGET);
    default:
        return 0;
    }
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

} // namespace


ManagedBridgeStatus RunManagedUiService(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    // 引数を取り出し、selector に対応する widget が対象に付いていなければ NOT_FOUND を返す。
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    const auto selector = static_cast<UISelector>(request.index);
    if (!HasWidgetFor(target, selector)) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // 対象に束縛済みの UI proxy。
    const auto ui = [&] { return ScriptProxyFor<ScriptUIProxy>(view); };
    switch (selector) {
    // Button・Image・Text・ポインターの状態を 1 つの整数で返す問い合わせ。
    case UISelector::WAS_CLICKED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasClicked()); });
    case UISelector::WAS_HOVER_ENTER:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasHoverEnter()); });
    case UISelector::WAS_HOVER_EXIT:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasHoverExit()); });
    case UISelector::IS_HOVERED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsHovered()); });
    case UISelector::IS_PRESSED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsPressed()); });
    case UISelector::IS_INTERACTABLE:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsInteractable()); });
    case UISelector::IS_IMAGE_ENABLED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsImageEnabled()); });
    case UISelector::IS_TEXT_ENABLED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsTextEnabled()); });
    case UISelector::IS_POINTER_OVERRIDDEN:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsPointerOverridden()); });
    case UISelector::IS_POINTER_OVER_UI:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsPointerOverUI()); });
    case UISelector::GET_BUTTON_PHASE:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().GetButtonPhase()); });
    // Canvas 上のマウス位置、Image と Text の色や値、フォーカスを返す問い合わせ。
    case UISelector::GET_CANVAS_MOUSE_POSITION:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ui().GetCanvasMousePosition();
            output.values = {value.x, value.y};
        });
    case UISelector::GET_IMAGE_FILL_AMOUNT:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.values = {ui().GetImageFillAmount()}; });
    case UISelector::GET_IMAGE_COLOR:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ui().GetImageColor();
            output.values = {value.x, value.y, value.z, value.w};
        });
    case UISelector::GET_TEXT:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.text.emplace_back(ui().GetText()); });
    case UISelector::GET_TEXT_COLOR:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ui().GetTextColor();
            output.values = {value.x, value.y, value.z, value.w};
        });
    case UISelector::GET_FOCUS:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.object = ui().GetFocus(); });
    // Button・Image・Text・Canvas の基本設定を書き換える。
    case UISelector::SET_BUTTON_INTERACTABLE:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetButtonInteractable(integer != 0); });
    case UISelector::SET_IMAGE_COLOR:
        return RunWithArguments(request, arguments, 0u, 4, 0, [&] { ui().SetImageColor(math::Vector4{values[0], values[1], values[2], values[3]}); });
    case UISelector::SET_TEXT:
        return RunWithArguments(request, arguments, 0u, 0, 1, [&] { ui().SetText(text[0]); });
    case UISelector::SET_TEXT_COLOR:
        return RunWithArguments(request, arguments, 0u, 4, 0, [&] { ui().SetTextColor(math::Vector4{values[0], values[1], values[2], values[3]}); });
    case UISelector::SET_CANVAS_SORT_ORDER:
        return RunWithIntArgument(request, arguments, 0, 0, [&] { ui().SetCanvasSortOrder(static_cast<int>(integer)); });
    // ポインター入力の上書きと解除。
    case UISelector::SET_POINTER: {
        if (request.flags != 0u || values.size() != 2 || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer != 0 && integer != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptUIProxy>(view).SetPointer(math::Vector2{values[0], values[1]}, integer != 0);
        break;
    }
    case UISelector::CLEAR_POINTER:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { ui().ClearPointer(); });
    // Image と Text の表示を書き換える。
    case UISelector::SET_IMAGE_SPRITE_RECT:
        return RunWithArguments(request, arguments, 0u, 6, 0, [&] { ui().SetImageSpriteRect(values[0], values[1], values[2], values[3], values[4], values[5]); });
    case UISelector::SET_IMAGE_TEXTURE:
        return RunWithArguments(request, arguments, 0u, 0, 1, [&] { ui().SetImageTexture(text[0]); });
    case UISelector::SET_IMAGE_FILL_AMOUNT:
        return RunWithArguments(request, arguments, 0u, 1, 0, [&] { ui().SetImageFillAmount(values[0]); });
    case UISelector::SET_IMAGE_ENABLED:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetImageEnabled(&target, integer != 0); });
    case UISelector::SET_TEXT_ENABLED:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetTextEnabled(&target, integer != 0); });
    // Slider の値・範囲・操作可否。
    case UISelector::GET_SLIDER_VALUE:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.values = {ui().GetSliderValue(&target)}; });
    case UISelector::SET_SLIDER_VALUE:
        return RunWithArguments(request, arguments, 0u, 1, 0, [&] { ui().SetSliderValue(&target, values[0]); });
    case UISelector::WAS_SLIDER_CHANGED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasSliderChanged(&target)); });
    case UISelector::SET_SLIDER_RANGE:
        return RunWithArguments(request, arguments, 0u, 2, 0, [&] { ui().SetSliderRange(&target, values[0], values[1]); });
    case UISelector::SET_SLIDER_INTERACTABLE:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetSliderInteractable(&target, integer != 0); });
    // Toggle の状態と操作可否。
    case UISelector::IS_TOGGLE_ON:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsToggleOn(&target)); });
    case UISelector::SET_TOGGLE_ON:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetToggleOn(&target, integer != 0); });
    case UISelector::WAS_TOGGLE_CHANGED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasToggleChanged(&target)); });
    case UISelector::SET_TOGGLE_INTERACTABLE:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetToggleInteractable(&target, integer != 0); });
    // ScrollView のスクロール位置と内容の大きさ。
    case UISelector::GET_SCROLL_POSITION:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ui().GetScrollPosition(&target);
            output.values = {value.x, value.y};
        });
    case UISelector::SET_SCROLL_POSITION:
        return RunWithArguments(request, arguments, 0u, 2, 0, [&] { ui().SetScrollPosition(&target, math::Vector2{values[0], values[1]}); });
    case UISelector::SET_SCROLL_CONTENT_SIZE:
        return RunWithArguments(request, arguments, 0u, 2, 0, [&] { ui().SetScrollContentSize(&target, math::Vector2{values[0], values[1]}); });
    case UISelector::WAS_SCROLL_CHANGED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasScrollChanged(&target)); });
    // InputField の文字列・確定・フォーカス。
    case UISelector::GET_FIELD_TEXT:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.text.emplace_back(ui().GetFieldText(&target)); });
    case UISelector::SET_FIELD_TEXT:
        return RunWithArguments(request, arguments, 0u, 0, 1, [&] { ui().SetFieldText(&target, text[0]); });
    case UISelector::WAS_FIELD_CHANGED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasFieldChanged(&target)); });
    case UISelector::WAS_SUBMITTED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasSubmitted(&target)); });
    case UISelector::IS_FIELD_FOCUSED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsFieldFocused(&target)); });
    case UISelector::SET_FIELD_FOCUSED:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetFieldFocused(&target, integer != 0); });
    // CanvasGroup の透明度・操作可否・レイキャスト遮断。
    case UISelector::GET_GROUP_ALPHA:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.values = {ui().GetGroupAlpha(&target)}; });
    case UISelector::SET_GROUP_ALPHA:
        return RunWithArguments(request, arguments, 0u, 1, 0, [&] { ui().SetGroupAlpha(&target, values[0]); });
    case UISelector::SET_GROUP_INTERACTABLE:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetGroupInteractable(&target, integer != 0); });
    case UISelector::SET_GROUP_BLOCKS_RAYCASTS:
        return RunWithBoolArgument(request, arguments, 0, 0, [&] { ui().SetGroupBlocksRaycasts(&target, integer != 0); });
    // キーボード・パッドのフォーカス操作。
    case UISelector::SET_FOCUS:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { ui().SetFocus(&target); });
    case UISelector::IS_FOCUSED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsFocused(&target)); });
    case UISelector::CLEAR_FOCUS:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { ui().ClearFocus(&target); });
    // ドラッグ元の状態。
    case UISelector::IS_DRAGGING:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsDragging(&target)); });
    case UISelector::WAS_DROPPED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasDropped(&target)); });
    case UISelector::GET_DROP_TARGET:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.object = ui().GetDropTarget(&target); });
    // ドロップ先が受け取った内容と、ドロップ中の強調状態。
    case UISelector::WAS_RECEIVED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().WasReceived(&target)); });
    case UISelector::GET_RECEIVED_FROM:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.object = ui().GetReceivedFrom(&target); });
    case UISelector::GET_RECEIVED_PAYLOAD:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.text.emplace_back(ui().GetReceivedPayload(&target)); });
    case UISelector::IS_DROP_HOVERED:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().IsDropHovered(&target)); });
    // Text の表示文字数 (タイプライター表示)。
    case UISelector::SET_VISIBLE_CHARACTERS:
        return RunWithIntArgument(request, arguments, 0, 0, [&] { ui().SetVisibleCharacters(&target, static_cast<int>(integer)); });
    case UISelector::GET_VISIBLE_CHARACTERS:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().GetVisibleCharacters(&target)); });
    case UISelector::GET_CHARACTER_COUNT:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] { output.integer = static_cast<int64_t>(ui().GetCharacterCount(&target)); });
    // Image と Text へのマテリアル上書きの設定・解除・確認。
    case UISelector::SET_MATERIAL:
        return RunWithArguments(request, arguments, 0u, 0, 1, [&] { ui().SetMaterial(&target, text[0]); });
    case UISelector::SET_MATERIAL_FLOAT:
        return RunWithArguments(request, arguments, 0u, 1, 1, [&] { ui().SetMaterialFloat(&target, text[0], values[0]); });
    case UISelector::SET_MATERIAL_VECTOR2:
        return RunWithArguments(request, arguments, 0u, 2, 1, [&] { ui().SetMaterialVector2(&target, text[0], values[0], values[1]); });
    case UISelector::SET_MATERIAL_VECTOR4:
        return RunWithArguments(request, arguments, 0u, 4, 1, [&] { ui().SetMaterialVector4(&target, text[0], math::Vector4{values[0], values[1], values[2], values[3]}); });
    case UISelector::SET_MATERIAL_COLOR:
        return RunWithArguments(request, arguments, 0u, 4, 1, [&] { ui().SetMaterialColor(&target, text[0], math::Vector4{values[0], values[1], values[2], values[3]}); });
    case UISelector::SET_MATERIAL_TEXTURE:
        return RunWithArguments(request, arguments, 0u, 0, 2, [&] { ui().SetMaterialTexture(&target, text[0], text[1]); });
    case UISelector::CLEAR_MATERIAL_OVERRIDE:
        return RunWithArguments(request, arguments, 0u, 0, 1, [&] { ui().ClearMaterialOverride(&target, text[0]); });
    case UISelector::CLEAR_MATERIAL_OVERRIDES:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { ui().ClearMaterialOverrides(&target); });
    case UISelector::HAS_MATERIAL_OVERRIDE:
        return RunWithArguments(request, arguments, 1u, 0, 1, [&] { output.integer = static_cast<int64_t>(ui().HasMaterialOverride(&target, text[0])); });
    // 子の検索と Canvas の寸法・深度モード・表面オフセット。
    case UISelector::FIND_CHILD:
        return RunWithArguments(request, arguments, 1u, 0, 1, [&] { output.object = ui().Find(&target, text[0]); });
    case UISelector::TRY_GET_CANVAS_SIZE:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            math::Vector2 value;
            output.integer = ui().TryGetCanvasSize(value, &target) ? 1 : 0;
            if (output.integer) {
                output.values = {value.x, value.y};
            }
        });
    case UISelector::GET_CANVAS_DEPTH_MODE: {
        if (request.flags != 1u || integer || !values.empty() || !text.empty() || arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(target.GetComponent<UICanvas>()->depthMode);
        break;
    }
    case UISelector::SET_CANVAS_DEPTH_MODE: {
        if (request.flags || integer < 0 || integer > 1 || !values.empty() || !text.empty() || arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        target.GetComponent<UICanvas>()->depthMode = static_cast<UICanvasDepthMode>(integer);
        break;
    }
    case UISelector::GET_CANVAS_SURFACE_OFFSET: {
        if (request.flags != 1u || integer || !values.empty() || !text.empty() || arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {target.GetComponent<UICanvas>()->surfaceOffset};
        break;
    }
    case UISelector::SET_CANVAS_SURFACE_OFFSET: {
        if (request.flags || integer || values.size() != 1 || !text.empty() || arguments.relatedId
            || !std::isfinite(values[0]) || values[0] < -1.0f || values[0] > 1.0f) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        target.GetComponent<UICanvas>()->surfaceOffset = values[0];
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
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
    const uint32_t kind = SingleWidgetKind(selector);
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
