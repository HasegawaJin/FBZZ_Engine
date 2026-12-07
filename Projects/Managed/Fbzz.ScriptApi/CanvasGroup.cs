/// @file    CanvasGroup.cs
/// @brief   CanvasGroup の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public sealed class CanvasGroup : NativeComponent
{
    internal CanvasGroup(GameObject owner, ulong lifetimeToken = 0) : base(owner, 24, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public float GetGroupAlpha() => WidgetUI().GetGroupAlpha();
    public void SetGroupAlpha(float alpha) => WidgetUI().SetGroupAlpha(alpha);
    public void SetGroupInteractable(bool interactable) => WidgetUI().SetGroupInteractable(interactable);
    public void SetGroupBlocksRaycasts(bool blocks) => WidgetUI().SetGroupBlocksRaycasts(blocks);
}
