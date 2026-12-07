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

public sealed class UIButton : NativeComponent
{
    internal UIButton(GameObject owner, ulong lifetimeToken = 0) : base(owner, 13, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool WasClicked() => WidgetUI().WasClicked();
    [ApiContract(Call = "read")]
    public bool WasHoverEnter() => WidgetUI().WasHoverEnter();
    [ApiContract(Call = "read")]
    public bool WasHoverExit() => WidgetUI().WasHoverExit();
    [ApiContract(Call = "read")]
    public bool IsHovered() => WidgetUI().IsHovered();
    [ApiContract(Call = "read")]
    public bool IsPressed() => WidgetUI().IsPressed();
    [ApiContract(Call = "read")]
    public bool IsInteractable() => WidgetUI().IsInteractable();
    [ApiContract(Call = "read")]
    public int GetButtonPhase() => WidgetUI().GetButtonPhase();
    public void SetButtonInteractable(bool interactable) => WidgetUI().SetButtonInteractable(interactable);
    public void SetFocus() => WidgetUI().SetFocus();
    [ApiContract(Call = "read")]
    public bool IsFocused() => WidgetUI().IsFocused();
    public void ClearFocus() => WidgetUI().ClearFocus();
}
