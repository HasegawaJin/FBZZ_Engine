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

/// @brief スライダーの型付き facade。
public sealed class Slider : NativeComponent
{
    internal Slider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 20, lifetimeToken) { }
    /// @brief スライダーの現在の値を返す。
    [ApiContract(Call = "read")]
    public float GetSliderValue() => WidgetUI().GetSliderValue();
    /// @brief スライダーの値を設定する。
    /// @param value 新しい値。
    public void SetSliderValue(float value) => WidgetUI().SetSliderValue(value);
    /// @brief 直近の UI 更新で値が変わったか。
    [ApiContract(Call = "read")]
    public bool WasSliderChanged() => WidgetUI().WasSliderChanged();
    /// @brief 値の範囲を設定する。
    /// @param minimum 最小値。
    /// @param maximum 最大値。
    public void SetSliderRange(float minimum, float maximum) => WidgetUI().SetSliderRange(minimum, maximum);
    /// @brief 操作を受け付けるかを設定する。
    /// @param interactable false なら操作できない。
    public void SetSliderInteractable(bool interactable) => WidgetUI().SetSliderInteractable(interactable);
}
