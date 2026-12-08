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

/// @brief オン・オフを切り替えるトグルの型付き facade。
public sealed class Toggle : NativeComponent
{
    internal Toggle(GameObject owner, ulong lifetimeToken = 0) : base(owner, 21, lifetimeToken) { }
    /// @brief トグルがオンか。
    [ApiContract(Call = "read")]
    public bool IsToggleOn() => WidgetUI().IsToggleOn();
    /// @brief トグルのオン・オフを設定する。
    /// @param isOn true でオン。
    public void SetToggleOn(bool isOn) => WidgetUI().SetToggleOn(isOn);
    /// @brief 直近の UI 更新でオン・オフが変わったか。
    [ApiContract(Call = "read")]
    public bool WasToggleChanged() => WidgetUI().WasToggleChanged();
    /// @brief 操作を受け付けるかを設定する。
    /// @param interactable false なら操作できない。
    public void SetToggleInteractable(bool interactable) => WidgetUI().SetToggleInteractable(interactable);
}
