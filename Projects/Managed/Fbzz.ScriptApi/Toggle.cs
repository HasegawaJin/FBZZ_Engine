/// @file    Toggle.cs
/// @brief   Toggle の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public sealed class Toggle : NativeComponent
{
    internal Toggle(GameObject owner, ulong lifetimeToken = 0) : base(owner, 21, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsToggleOn() => WidgetUI().IsToggleOn();
    public void SetToggleOn(bool isOn) => WidgetUI().SetToggleOn(isOn);
    [ApiContract(Call = "read")]
    public bool WasToggleChanged() => WidgetUI().WasToggleChanged();
    public void SetToggleInteractable(bool interactable) => WidgetUI().SetToggleInteractable(interactable);
}
