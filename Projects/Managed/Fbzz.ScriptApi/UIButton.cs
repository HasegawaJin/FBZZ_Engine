/// @file    UIButton.cs
/// @brief   UIButton の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief ボタンの型付き facade。クリックやホバーは UI が描画で立てた 1 フレーム限りのフラグを、次のフレームの Update で読む (1 フレーム遅れる)。
public sealed class UIButton : NativeComponent
{
    internal UIButton(GameObject owner, ulong lifetimeToken = 0) : base(owner, 13, lifetimeToken) { }
    /// @brief 直近の UI 更新でクリックされたか。
    [ApiContract(Call = "read")]
    public bool WasClicked() => WidgetUI().WasClicked();
    /// @brief ホバーが入ったフレームか。
    [ApiContract(Call = "read")]
    public bool WasHoverEnter() => WidgetUI().WasHoverEnter();
    /// @brief ホバーが出たフレームか。
    [ApiContract(Call = "read")]
    public bool WasHoverExit() => WidgetUI().WasHoverExit();
    /// @brief カーソルが乗っているか。
    [ApiContract(Call = "read")]
    public bool IsHovered() => WidgetUI().IsHovered();
    /// @brief 押下中か。
    [ApiContract(Call = "read")]
    public bool IsPressed() => WidgetUI().IsPressed();
    /// @brief 操作を受け付けるか。
    [ApiContract(Call = "read")]
    public bool IsInteractable() => WidgetUI().IsInteractable();
    /// @brief 当たり状態を整数で返す。0 は通常、1 はホバー、2 は押下、3 は無効 (enabled が false か操作不可)。
    [ApiContract(Call = "read")]
    public int GetButtonPhase() => WidgetUI().GetButtonPhase();
    /// @brief 操作を受け付けるかを設定する。
    /// @param interactable false なら操作できない。
    public void SetButtonInteractable(bool interactable) => WidgetUI().SetButtonInteractable(interactable);
    /// @brief この要素へフォーカスを移す。
    public void SetFocus() => WidgetUI().SetFocus();
    /// @brief この要素にフォーカスがあるか。
    [ApiContract(Call = "read")]
    public bool IsFocused() => WidgetUI().IsFocused();
    /// @brief フォーカスを外す。
    public void ClearFocus() => WidgetUI().ClearFocus();
}
