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
    /// @brief ボタンが直近の UI 更新でクリックされたか。
    [ApiContract(Call = "read")]
    public bool WasClicked() => Invoke(UISelector.WAS_CLICKED).Flag;
    /// @brief ボタンにホバーが入ったフレームか。
    [ApiContract(Call = "read")]
    public bool WasHoverEnter() => Invoke(UISelector.WAS_HOVER_ENTER).Flag;
    /// @brief ボタンからホバーが出たフレームか。
    [ApiContract(Call = "read")]
    public bool WasHoverExit() => Invoke(UISelector.WAS_HOVER_EXIT).Flag;
    /// @brief ボタンにカーソルが乗っているか。
    [ApiContract(Call = "read")]
    public bool IsHovered() => Invoke(UISelector.IS_HOVERED).Flag;
    /// @brief ボタンが押下中か。
    [ApiContract(Call = "read")]
    public bool IsPressed() => Invoke(UISelector.IS_PRESSED).Flag;
    /// @brief ボタンが操作できるか。
    [ApiContract(Call = "read")]
    public bool IsInteractable() => Invoke(UISelector.IS_INTERACTABLE).Flag;
    /// @brief UIImage が有効か。
    [ApiContract(Call = "read")]
    public bool IsImageEnabled() => Invoke(UISelector.IS_IMAGE_ENABLED).Flag;
    /// @brief UIText が有効か。
    [ApiContract(Call = "read")]
    public bool IsTextEnabled() => Invoke(UISelector.IS_TEXT_ENABLED).Flag;
    /// @brief ポインターが SetPointer で OS のマウスから差し替えられているか。
    [ApiContract(Call = "read")]
    public bool IsPointerOverridden() => Invoke(UISelector.IS_POINTER_OVERRIDDEN).Flag;
    /// @brief 現在のポインターが、入力を受ける UI の矩形の内側にあるか。クリックやフォーカスは変えない。ゲーム入力を処理する前の問い合わせに使う。
    [ApiContract(Call = "read")]
    public bool IsPointerOverUI() => Invoke(UISelector.IS_POINTER_OVER_UI).Flag;
    /// @brief ボタンの当たり状態。0 は通常、1 はホバー、2 は押下、3 は無効 (ボタンが無い、無効、操作不可)。
    [ApiContract(Call = "read")]
    public int GetButtonPhase() => Invoke(UISelector.GET_BUTTON_PHASE).Int32;
    /// @brief 直近の UI 更新で解決したマウス位置。Canvas 空間で原点は左上。シーンで最初に見つかった Canvas の値で、UI がまだ回っていなければ (0, 0)。
    [ApiContract(Call = "read")]
    public Vector2 GetCanvasMousePosition() => Invoke(UISelector.GET_CANVAS_MOUSE_POSITION).Vector2;
    /// @brief UIImage の塗り潰し量 (0 〜 1)。UIImage が無ければ 0。
    [ApiContract(Call = "read")]
    public float GetImageFillAmount() => Invoke(UISelector.GET_IMAGE_FILL_AMOUNT).Scalar;
    /// @brief UIImage の色 (RGBA)。UIImage が無ければ白。
    [ApiContract(Call = "read")]
    public Vector4 GetImageColor() => Invoke(UISelector.GET_IMAGE_COLOR).Vector4;
    /// @brief UIText の文字列。UIText が無ければ空。
    [ApiContract(Call = "read")]
    public string GetText() => Invoke(UISelector.GET_TEXT).String;
    /// @brief UIText の色 (RGBA)。UIText が無ければ白。
    [ApiContract(Call = "read")]
    public Vector4 GetTextColor() => Invoke(UISelector.GET_TEXT_COLOR).Vector4;
    /// @brief 現在フォーカスを持つ GameObject。無ければ null。
    [ApiContract(Call = "read")]
    public GameObject? GetFocus() => Invoke(UISelector.GET_FOCUS).GameObject;
    /// @brief ボタンの操作可否を設定する。
    /// @param interactable false なら操作できない。
    public void SetButtonInteractable(bool interactable) => Invoke(UISelector.SET_BUTTON_INTERACTABLE, interactable ? 1 : 0);
    /// @brief UIImage の色を設定する。
    /// @param color RGBA。
    public void SetImageColor(Vector4 color) => Invoke(UISelector.SET_IMAGE_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    /// @brief UIText の文字列を設定する。
    /// @param text 表示する文字列。
    public void SetText(string text) => Invoke(UISelector.SET_TEXT, text: [text]);
    /// @brief UIText の色を設定する。
    /// @param color RGBA。
    public void SetTextColor(Vector4 color) => Invoke(UISelector.SET_TEXT_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    /// @brief Canvas の描画順を設定する。大きいほど手前。
    /// @param order 描画順。
    public void SetCanvasSortOrder(int order) => Invoke(UISelector.SET_CANVAS_SORT_ORDER, (long)order);
    /// @brief UI が使うポインターを、OS のマウスから差し替える (パッド操作のカーソルなど)。毎フレーム呼ぶこと。1 フレーム途切れると OS のマウスへ戻る。
    /// @param position Canvas 空間の座標。
    /// @param pressed 押下状態。
    public void SetPointer(Vector2 position, bool pressed) => Invoke(UISelector.SET_POINTER, pressed ? 1 : 0, values: [position.X, position.Y]);
    /// @brief ポインターの差し替えを解除し、OS のマウスへ戻す。
    public void ClearPointer() => Invoke(UISelector.CLEAR_POINTER);
    /// @brief スプライトシートのピクセル矩形を、テクスチャの大きさで正規化して UIImage の UV に設定する。
    /// @param x 矩形の左端 [pixel]。
    /// @param y 矩形の上端 [pixel]。
    /// @param width 矩形の幅 [pixel]。
    /// @param height 矩形の高さ [pixel]。
    /// @param textureWidth テクスチャの幅 [pixel]。
    /// @param textureHeight テクスチャの高さ [pixel]。
    public void SetImageSpriteRect(float x, float y, float width, float height, float textureWidth, float textureHeight) => Invoke(UISelector.SET_IMAGE_SPRITE_RECT, values: [x, y, width, height, textureWidth, textureHeight]);
    /// @brief UIImage の画像を差し替える。
    /// @param path 画像のパス、または Sprite サブアセットの参照 (例 "Assets/UI/Atlas.png::sprite::&lt;id&gt;")。
    public void SetImageTexture(string path) => Invoke(UISelector.SET_IMAGE_TEXTURE, text: [path]);
    /// @brief UIImage の塗り潰し量を設定する。体力ゲージなどに使う。
    /// @param amount 塗り潰し量。0 〜 1 に丸められる。
    public void SetImageFillAmount(float amount) => Invoke(UISelector.SET_IMAGE_FILL_AMOUNT, values: [amount]);
    /// @brief UIImage の有効・無効を切り替える。
    /// @param enabled true で有効。
    public void SetImageEnabled(bool enabled) => Invoke(UISelector.SET_IMAGE_ENABLED, enabled ? 1 : 0);
    /// @brief UIText の有効・無効を切り替える。
    /// @param enabled true で有効。
    public void SetTextEnabled(bool enabled) => Invoke(UISelector.SET_TEXT_ENABLED, enabled ? 1 : 0);
    /// @brief スライダーの現在の値。
    [ApiContract(Call = "read")]
    public float GetSliderValue() => Invoke(UISelector.GET_SLIDER_VALUE).Scalar;
    /// @brief スライダーの値を設定する。
    /// @param value 新しい値。
    public void SetSliderValue(float value) => Invoke(UISelector.SET_SLIDER_VALUE, values: [value]);
    /// @brief 直近の UI 更新でスライダーの値が変わったか。
    [ApiContract(Call = "read")]
    public bool WasSliderChanged() => Invoke(UISelector.WAS_SLIDER_CHANGED).Flag;
    /// @brief スライダーの値の範囲を設定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public void SetSliderRange(float minimum, float maximum) => Invoke(UISelector.SET_SLIDER_RANGE, values: [minimum, maximum]);
    /// @brief スライダーの操作可否を設定する。
    /// @param interactable false なら操作できない。
    public void SetSliderInteractable(bool interactable) => Invoke(UISelector.SET_SLIDER_INTERACTABLE, interactable ? 1 : 0);
    /// @brief トグルがオンか。
    [ApiContract(Call = "read")]
    public bool IsToggleOn() => Invoke(UISelector.IS_TOGGLE_ON).Flag;
    /// @brief トグルのオン・オフを設定する。
    /// @param isOn true でオン。
    public void SetToggleOn(bool isOn) => Invoke(UISelector.SET_TOGGLE_ON, isOn ? 1 : 0);
    /// @brief 直近の UI 更新でトグルが切り替わったか。
    [ApiContract(Call = "read")]
    public bool WasToggleChanged() => Invoke(UISelector.WAS_TOGGLE_CHANGED).Flag;
    /// @brief トグルの操作可否を設定する。
    /// @param interactable false なら操作できない。
    public void SetToggleInteractable(bool interactable) => Invoke(UISelector.SET_TOGGLE_INTERACTABLE, interactable ? 1 : 0);
    /// @brief スクロール位置。
    [ApiContract(Call = "read")]
    public Vector2 GetScrollPosition() => Invoke(UISelector.GET_SCROLL_POSITION).Vector2;
    /// @brief スクロール位置を設定する。
    /// @param position 新しい位置。
    public void SetScrollPosition(Vector2 position) => Invoke(UISelector.SET_SCROLL_POSITION, values: [position.X, position.Y]);
    /// @brief スクロールさせる内容の大きさを設定する。
    /// @param size 内容の大きさ。
    public void SetScrollContentSize(Vector2 size) => Invoke(UISelector.SET_SCROLL_CONTENT_SIZE, values: [size.X, size.Y]);
    /// @brief 直近の UI 更新でスクロール位置が変わったか。
    [ApiContract(Call = "read")]
    public bool WasScrollChanged() => Invoke(UISelector.WAS_SCROLL_CHANGED).Flag;
    /// @brief 文字入力欄の現在の文字列。
    [ApiContract(Call = "read")]
    public string GetFieldText() => Invoke(UISelector.GET_FIELD_TEXT).String;
    /// @brief 文字入力欄の文字列を設定する。
    /// @param text 新しい文字列。
    public void SetFieldText(string text) => Invoke(UISelector.SET_FIELD_TEXT, text: [text]);
    /// @brief 直近の UI 更新で文字入力欄の文字列が変わったか。
    [ApiContract(Call = "read")]
    public bool WasFieldChanged() => Invoke(UISelector.WAS_FIELD_CHANGED).Flag;
    /// @brief 直近の UI 更新で文字入力が確定されたか。
    [ApiContract(Call = "read")]
    public bool WasSubmitted() => Invoke(UISelector.WAS_SUBMITTED).Flag;
    /// @brief 文字入力欄にフォーカスがあるか。
    [ApiContract(Call = "read")]
    public bool IsFieldFocused() => Invoke(UISelector.IS_FIELD_FOCUSED).Flag;
    /// @brief 文字入力欄のフォーカスを設定する。
    /// @param focused true でフォーカスを与える。
    public void SetFieldFocused(bool focused) => Invoke(UISelector.SET_FIELD_FOCUSED, focused ? 1 : 0);
    /// @brief CanvasGroup の不透明度。
    [ApiContract(Call = "read")]
    public float GetGroupAlpha() => Invoke(UISelector.GET_GROUP_ALPHA).Scalar;
    /// @brief CanvasGroup の不透明度を設定する。
    /// @param alpha 不透明度。
    public void SetGroupAlpha(float alpha) => Invoke(UISelector.SET_GROUP_ALPHA, values: [alpha]);
    /// @brief CanvasGroup 配下の操作可否を設定する。
    /// @param interactable false なら操作できない。
    public void SetGroupInteractable(bool interactable) => Invoke(UISelector.SET_GROUP_INTERACTABLE, interactable ? 1 : 0);
    /// @brief CanvasGroup が下の UI へのレイキャスト (当たり判定) を遮るかを設定する。
    /// @param blocks true で遮る。
    public void SetGroupBlocksRaycasts(bool blocks) => Invoke(UISelector.SET_GROUP_BLOCKS_RAYCASTS, blocks ? 1 : 0);
    /// @brief この GameObject へフォーカスを移す。
    public void SetFocus() => Invoke(UISelector.SET_FOCUS);
    /// @brief この GameObject にフォーカスがあるか。
    [ApiContract(Call = "read")]
    public bool IsFocused() => Invoke(UISelector.IS_FOCUSED).Flag;
    /// @brief フォーカスを外す。
    public void ClearFocus() => Invoke(UISelector.CLEAR_FOCUS);
    /// @brief Draggable として現在ドラッグされているか。
    [ApiContract(Call = "read")]
    public bool IsDragging() => Invoke(UISelector.IS_DRAGGING).Flag;
    /// @brief Draggable が直前のフレームでドロップされたか。1 フレームだけ true になる。
    [ApiContract(Call = "read")]
    public bool WasDropped() => Invoke(UISelector.WAS_DROPPED).Flag;
    /// @brief 直近にドロップを受け付けた UI 要素。受け皿が無ければ null。
    [ApiContract(Call = "read")]
    public GameObject? GetDropTarget() => Invoke(UISelector.GET_DROP_TARGET).GameObject;
    /// @brief DropTarget がドロップを受け取った直後か。1 フレームだけ true になる。
    [ApiContract(Call = "read")]
    public bool WasReceived() => Invoke(UISelector.WAS_RECEIVED).Flag;
    /// @brief 直近に受け入れたドロップのドラッグ元。無ければ null。
    [ApiContract(Call = "read")]
    public GameObject? GetReceivedFrom() => Invoke(UISelector.GET_RECEIVED_FROM).GameObject;
    /// @brief 直近に受け入れたドロップの payload (ドラッグ元が持つ識別子)。無ければ空文字。
    [ApiContract(Call = "read")]
    public string GetReceivedPayload() => Invoke(UISelector.GET_RECEIVED_PAYLOAD).String;
    /// @brief ドラッグ中の要素が DropTarget の上にあるか。
    [ApiContract(Call = "read")]
    public bool IsDropHovered() => Invoke(UISelector.IS_DROP_HOVERED).Flag;
    /// @brief UIText の先頭から表示する文字数を設定する。
    /// @param count 表示する文字数。
    public void SetVisibleCharacters(int count) => Invoke(UISelector.SET_VISIBLE_CHARACTERS, (long)count);
    /// @brief UIText の先頭から表示している文字数。
    [ApiContract(Call = "read")]
    public int GetVisibleCharacters() => Invoke(UISelector.GET_VISIBLE_CHARACTERS).Int32;
    /// @brief UIText の全文字数。
    [ApiContract(Call = "read")]
    public int GetCharacterCount() => Invoke(UISelector.GET_CHARACTER_COUNT).Int32;
    /// @brief UIImage のマテリアルを差し替える。
    /// @param path マテリアルのパス。
    public void SetMaterial(string path) => Invoke(UISelector.SET_MATERIAL, text: [path]);
    /// @brief UIImage の個別のマテリアル上書きに float を設定する。共有の .mat は変更せず、シーンにも保存されない。
    /// @param parameter シェーダーの変数名。
    /// @param value 値。
    public void SetMaterialFloat(string parameter, float value) => Invoke(UISelector.SET_MATERIAL_FLOAT, values: [value], text: [parameter]);
    /// @brief UIImage の個別のマテリアル上書きに 2 成分のベクトルを設定する。共有の .mat は変更せず、シーンにも保存されない。
    /// @param parameter シェーダーの変数名。
    /// @param x X 成分。
    /// @param y Y 成分。
    public void SetMaterialVector2(string parameter, float x, float y) => Invoke(UISelector.SET_MATERIAL_VECTOR2, values: [x, y], text: [parameter]);
    /// @brief UIImage の個別のマテリアル上書きに 4 成分のベクトルを設定する。共有の .mat は変更せず、シーンにも保存されない。
    /// @param parameter シェーダーの変数名。
    /// @param value 値。
    public void SetMaterialVector4(string parameter, Vector4 value) => Invoke(UISelector.SET_MATERIAL_VECTOR4, values: [value.X, value.Y, value.Z, value.W], text: [parameter]);
    /// @brief UIImage の個別のマテリアル上書きに色を設定する。共有の .mat は変更せず、シーンにも保存されない。
    /// @param parameter シェーダーの変数名。
    /// @param color RGBA。
    public void SetMaterialColor(string parameter, Vector4 color) => Invoke(UISelector.SET_MATERIAL_COLOR, values: [color.X, color.Y, color.Z, color.W], text: [parameter]);
    /// @brief UIImage の個別のマテリアル上書きにテクスチャを設定する。共有の .mat は変更せず、シーンにも保存されない。
    /// @param slot テクスチャのスロット名。
    /// @param texturePath テクスチャのパス。
    public void SetMaterialTexture(string slot, string texturePath) => Invoke(UISelector.SET_MATERIAL_TEXTURE, text: [slot, texturePath]);
    /// @brief 指定したパラメーターのマテリアル上書きを解除する。
    /// @param parameter シェーダーの変数名。
    public void ClearMaterialOverride(string parameter) => Invoke(UISelector.CLEAR_MATERIAL_OVERRIDE, text: [parameter]);
    /// @brief マテリアルの上書きをすべて解除する。
    public void ClearMaterialOverrides() => Invoke(UISelector.CLEAR_MATERIAL_OVERRIDES);
    /// @brief 指定したパラメーターが上書きされているか。
    /// @param parameter シェーダーの変数名。
    [ApiContract(Call = "read")]
    public bool HasMaterialOverride(string parameter) => Invoke(UISelector.HAS_MATERIAL_OVERRIDE, text: [parameter]).Flag;
    /// @brief 直下の子から、名前が一致する 1 つを返す。孫は探さない。
    /// @param childName 子の名前。
    /// @return 見つからなければ null。
    [ApiContract(Call = "read")]
    public GameObject? Find(string childName) => Invoke(UISelector.FIND_CHILD, text: [childName]).GameObject;
    /// @brief 実ビューポートに対応する Canvas 全体の大きさを返す (safeArea を引く前)。
    /// @param size Canvas の大きさ。取得できなければ既定値。
    /// @return 取得できたら true。
    public bool TryGetCanvasSize(out Vector2 size)
    {
        NativeServiceResult result = Invoke(UISelector.TRY_GET_CANVAS_SIZE);
        if (!result.Flag) { size = default; return false; }
        size = result.Vector2; return true;
    }
    /// @brief ワールド空間の Canvas の深度の扱いを返す。
    [ApiContract(Call = "read", Summary = "World/camera-space UI occlusion against opaque scene meshes.")]
    public CanvasDepthMode GetCanvasDepthMode() => (CanvasDepthMode)Invoke(UISelector.GET_CANVAS_DEPTH_MODE).Integer;
    /// @brief ワールド空間の Canvas の深度の扱いを設定する。
    /// @param mode 深度の扱い。
    public void SetCanvasDepthMode(CanvasDepthMode mode) => Invoke(UISelector.SET_CANVAS_DEPTH_MODE, (long)mode);
    /// @brief Canvas を面から浮かせる距離 [m]。
    [ApiContract(Call = "read", Units = "m")]
    public float GetCanvasSurfaceOffset() => Invoke(UISelector.GET_CANVAS_SURFACE_OFFSET).Scalar;
    /// @brief Canvas を面から浮かせる距離を設定する。Canvas の手前方向 (ローカル -Z) に動く。
    /// @param metres 距離 [m]。-1 〜 1 の範囲。
    [ApiContract(ParameterUnits = new[] { "metres=m" }, Summary = "Offset toward the canvas front (-local Z); valid range -1..1 metres.")]
    public void SetCanvasSurfaceOffset(float metres) => Invoke(UISelector.SET_CANVAS_SURFACE_OFFSET, values: [metres]);
}
