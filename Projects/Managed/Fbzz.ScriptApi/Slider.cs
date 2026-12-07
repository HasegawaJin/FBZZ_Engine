/// @file    Slider.cs
/// @brief   Slider の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public sealed class Slider : NativeComponent
{
    internal Slider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 20, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public float GetSliderValue() => WidgetUI().GetSliderValue();
    public void SetSliderValue(float value) => WidgetUI().SetSliderValue(value);
    [ApiContract(Call = "read")]
    public bool WasSliderChanged() => WidgetUI().WasSliderChanged();
    public void SetSliderRange(float minimum, float maximum) => WidgetUI().SetSliderRange(minimum, maximum);
    public void SetSliderInteractable(bool interactable) => WidgetUI().SetSliderInteractable(interactable);
}
