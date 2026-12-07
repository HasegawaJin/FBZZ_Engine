/// @file    UI.cs
/// @brief   所有者の widget を各操作で解決する UI サービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note 所有者の widget を各操作で解決するサービス。型付き Component の保持寿命とは区別する。
public sealed class UI
{
    internal UI(GameObject owner) { m_owner = owner; }
    readonly GameObject m_owner;
    NativeServiceResult Invoke<TSelector>(TSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default) where TSelector : unmanaged, Enum
        => OwnerServiceCall.Invoke(m_owner, selector, integer, values, text);
    [ApiContract(Call = "read")]
    public bool WasClicked() => Invoke(UISelector.WAS_CLICKED).Flag;
    [ApiContract(Call = "read")]
    public bool WasHoverEnter() => Invoke(UISelector.WAS_HOVER_ENTER).Flag;
    [ApiContract(Call = "read")]
    public bool WasHoverExit() => Invoke(UISelector.WAS_HOVER_EXIT).Flag;
    [ApiContract(Call = "read")]
    public bool IsHovered() => Invoke(UISelector.IS_HOVERED).Flag;
    [ApiContract(Call = "read")]
    public bool IsPressed() => Invoke(UISelector.IS_PRESSED).Flag;
    [ApiContract(Call = "read")]
    public bool IsInteractable() => Invoke(UISelector.IS_INTERACTABLE).Flag;
    [ApiContract(Call = "read")]
    public bool IsImageEnabled() => Invoke(UISelector.IS_IMAGE_ENABLED).Flag;
    [ApiContract(Call = "read")]
    public bool IsTextEnabled() => Invoke(UISelector.IS_TEXT_ENABLED).Flag;
    [ApiContract(Call = "read")]
    public bool IsPointerOverridden() => Invoke(UISelector.IS_POINTER_OVERRIDDEN).Flag;
    [ApiContract(Call = "read")]
    public bool IsPointerOverUI() => Invoke(UISelector.IS_POINTER_OVER_UI).Flag;
    [ApiContract(Call = "read")]
    public int GetButtonPhase() => Invoke(UISelector.GET_BUTTON_PHASE).Int32;
    [ApiContract(Call = "read")]
    public Vector2 GetCanvasMousePosition() => Invoke(UISelector.GET_CANVAS_MOUSE_POSITION).Vector2;
    [ApiContract(Call = "read")]
    public float GetImageFillAmount() => Invoke(UISelector.GET_IMAGE_FILL_AMOUNT).Scalar;
    [ApiContract(Call = "read")]
    public Vector4 GetImageColor() => Invoke(UISelector.GET_IMAGE_COLOR).Vector4;
    [ApiContract(Call = "read")]
    public string GetText() => Invoke(UISelector.GET_TEXT).String;
    [ApiContract(Call = "read")]
    public Vector4 GetTextColor() => Invoke(UISelector.GET_TEXT_COLOR).Vector4;
    [ApiContract(Call = "read")]
    public GameObject? GetFocus() => Invoke(UISelector.GET_FOCUS).GameObject;
    public void SetButtonInteractable(bool interactable) => Invoke(UISelector.SET_BUTTON_INTERACTABLE, interactable ? 1 : 0);
    public void SetImageColor(Vector4 color) => Invoke(UISelector.SET_IMAGE_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    public void SetText(string text) => Invoke(UISelector.SET_TEXT, text: [text]);
    public void SetTextColor(Vector4 color) => Invoke(UISelector.SET_TEXT_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    public void SetCanvasSortOrder(int order) => Invoke(UISelector.SET_CANVAS_SORT_ORDER, (long)order);
    public void SetPointer(Vector2 position, bool pressed) => Invoke(UISelector.SET_POINTER, pressed ? 1 : 0, values: [position.X, position.Y]);
    public void ClearPointer() => Invoke(UISelector.CLEAR_POINTER);
    public void SetImageSpriteRect(float x, float y, float width, float height, float textureWidth, float textureHeight) => Invoke(UISelector.SET_IMAGE_SPRITE_RECT, values: [x, y, width, height, textureWidth, textureHeight]);
    public void SetImageTexture(string path) => Invoke(UISelector.SET_IMAGE_TEXTURE, text: [path]);
    public void SetImageFillAmount(float amount) => Invoke(UISelector.SET_IMAGE_FILL_AMOUNT, values: [amount]);
    public void SetImageEnabled(bool enabled) => Invoke(UISelector.SET_IMAGE_ENABLED, enabled ? 1 : 0);
    public void SetTextEnabled(bool enabled) => Invoke(UISelector.SET_TEXT_ENABLED, enabled ? 1 : 0);
    [ApiContract(Call = "read")]
    public float GetSliderValue() => Invoke(UISelector.GET_SLIDER_VALUE).Scalar;
    public void SetSliderValue(float value) => Invoke(UISelector.SET_SLIDER_VALUE, values: [value]);
    [ApiContract(Call = "read")]
    public bool WasSliderChanged() => Invoke(UISelector.WAS_SLIDER_CHANGED).Flag;
    public void SetSliderRange(float minimum, float maximum) => Invoke(UISelector.SET_SLIDER_RANGE, values: [minimum, maximum]);
    public void SetSliderInteractable(bool interactable) => Invoke(UISelector.SET_SLIDER_INTERACTABLE, interactable ? 1 : 0);
    [ApiContract(Call = "read")]
    public bool IsToggleOn() => Invoke(UISelector.IS_TOGGLE_ON).Flag;
    public void SetToggleOn(bool isOn) => Invoke(UISelector.SET_TOGGLE_ON, isOn ? 1 : 0);
    [ApiContract(Call = "read")]
    public bool WasToggleChanged() => Invoke(UISelector.WAS_TOGGLE_CHANGED).Flag;
    public void SetToggleInteractable(bool interactable) => Invoke(UISelector.SET_TOGGLE_INTERACTABLE, interactable ? 1 : 0);
    [ApiContract(Call = "read")]
    public Vector2 GetScrollPosition() => Invoke(UISelector.GET_SCROLL_POSITION).Vector2;
    public void SetScrollPosition(Vector2 position) => Invoke(UISelector.SET_SCROLL_POSITION, values: [position.X, position.Y]);
    public void SetScrollContentSize(Vector2 size) => Invoke(UISelector.SET_SCROLL_CONTENT_SIZE, values: [size.X, size.Y]);
    [ApiContract(Call = "read")]
    public bool WasScrollChanged() => Invoke(UISelector.WAS_SCROLL_CHANGED).Flag;
    [ApiContract(Call = "read")]
    public string GetFieldText() => Invoke(UISelector.GET_FIELD_TEXT).String;
    public void SetFieldText(string text) => Invoke(UISelector.SET_FIELD_TEXT, text: [text]);
    [ApiContract(Call = "read")]
    public bool WasFieldChanged() => Invoke(UISelector.WAS_FIELD_CHANGED).Flag;
    [ApiContract(Call = "read")]
    public bool WasSubmitted() => Invoke(UISelector.WAS_SUBMITTED).Flag;
    [ApiContract(Call = "read")]
    public bool IsFieldFocused() => Invoke(UISelector.IS_FIELD_FOCUSED).Flag;
    public void SetFieldFocused(bool focused) => Invoke(UISelector.SET_FIELD_FOCUSED, focused ? 1 : 0);
    [ApiContract(Call = "read")]
    public float GetGroupAlpha() => Invoke(UISelector.GET_GROUP_ALPHA).Scalar;
    public void SetGroupAlpha(float alpha) => Invoke(UISelector.SET_GROUP_ALPHA, values: [alpha]);
    public void SetGroupInteractable(bool interactable) => Invoke(UISelector.SET_GROUP_INTERACTABLE, interactable ? 1 : 0);
    public void SetGroupBlocksRaycasts(bool blocks) => Invoke(UISelector.SET_GROUP_BLOCKS_RAYCASTS, blocks ? 1 : 0);
    public void SetFocus() => Invoke(UISelector.SET_FOCUS);
    [ApiContract(Call = "read")]
    public bool IsFocused() => Invoke(UISelector.IS_FOCUSED).Flag;
    public void ClearFocus() => Invoke(UISelector.CLEAR_FOCUS);
    [ApiContract(Call = "read")]
    public bool IsDragging() => Invoke(UISelector.IS_DRAGGING).Flag;
    [ApiContract(Call = "read")]
    public bool WasDropped() => Invoke(UISelector.WAS_DROPPED).Flag;
    [ApiContract(Call = "read")]
    public GameObject? GetDropTarget() => Invoke(UISelector.GET_DROP_TARGET).GameObject;
    [ApiContract(Call = "read")]
    public bool WasReceived() => Invoke(UISelector.WAS_RECEIVED).Flag;
    [ApiContract(Call = "read")]
    public GameObject? GetReceivedFrom() => Invoke(UISelector.GET_RECEIVED_FROM).GameObject;
    [ApiContract(Call = "read")]
    public string GetReceivedPayload() => Invoke(UISelector.GET_RECEIVED_PAYLOAD).String;
    [ApiContract(Call = "read")]
    public bool IsDropHovered() => Invoke(UISelector.IS_DROP_HOVERED).Flag;
    public void SetVisibleCharacters(int count) => Invoke(UISelector.SET_VISIBLE_CHARACTERS, (long)count);
    [ApiContract(Call = "read")]
    public int GetVisibleCharacters() => Invoke(UISelector.GET_VISIBLE_CHARACTERS).Int32;
    [ApiContract(Call = "read")]
    public int GetCharacterCount() => Invoke(UISelector.GET_CHARACTER_COUNT).Int32;
    public void SetMaterial(string path) => Invoke(UISelector.SET_MATERIAL, text: [path]);
    public void SetMaterialFloat(string parameter, float value) => Invoke(UISelector.SET_MATERIAL_FLOAT, values: [value], text: [parameter]);
    public void SetMaterialVector2(string parameter, float x, float y) => Invoke(UISelector.SET_MATERIAL_VECTOR2, values: [x, y], text: [parameter]);
    public void SetMaterialVector4(string parameter, Vector4 value) => Invoke(UISelector.SET_MATERIAL_VECTOR4, values: [value.X, value.Y, value.Z, value.W], text: [parameter]);
    public void SetMaterialColor(string parameter, Vector4 color) => Invoke(UISelector.SET_MATERIAL_COLOR, values: [color.X, color.Y, color.Z, color.W], text: [parameter]);
    public void SetMaterialTexture(string slot, string texturePath) => Invoke(UISelector.SET_MATERIAL_TEXTURE, text: [slot, texturePath]);
    public void ClearMaterialOverride(string parameter) => Invoke(UISelector.CLEAR_MATERIAL_OVERRIDE, text: [parameter]);
    public void ClearMaterialOverrides() => Invoke(UISelector.CLEAR_MATERIAL_OVERRIDES);
    [ApiContract(Call = "read")]
    public bool HasMaterialOverride(string parameter) => Invoke(UISelector.HAS_MATERIAL_OVERRIDE, text: [parameter]).Flag;
    [ApiContract(Call = "read")]
    public GameObject? Find(string childName) => Invoke(UISelector.FIND_CHILD, text: [childName]).GameObject;
    public bool TryGetCanvasSize(out Vector2 size)
    {
        NativeServiceResult result = Invoke(UISelector.TRY_GET_CANVAS_SIZE);
        if (!result.Flag) { size = default; return false; }
        size = result.Vector2; return true;
    }
    [ApiContract(Call = "read", Summary = "World/camera-space UI occlusion against opaque scene meshes.")]
    public CanvasDepthMode GetCanvasDepthMode() => (CanvasDepthMode)Invoke(UISelector.GET_CANVAS_DEPTH_MODE).Integer;
    public void SetCanvasDepthMode(CanvasDepthMode mode) => Invoke(UISelector.SET_CANVAS_DEPTH_MODE, (long)mode);
    [ApiContract(Call = "read", Units = "m")]
    public float GetCanvasSurfaceOffset() => Invoke(UISelector.GET_CANVAS_SURFACE_OFFSET).Scalar;
    [ApiContract(ParameterUnits = new[] { "metres=m" }, Summary = "Offset toward the canvas front (-local Z); valid range -1..1 metres.")]
    public void SetCanvasSurfaceOffset(float metres) => Invoke(UISelector.SET_CANVAS_SURFACE_OFFSET, values: [metres]);
}
