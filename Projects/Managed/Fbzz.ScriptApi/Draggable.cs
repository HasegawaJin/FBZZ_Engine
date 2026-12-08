/// @file    Draggable.cs
/// @brief   Draggable の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief UI 要素をドラッグ元にする Draggable の型付き facade。
public sealed class Draggable : NativeComponent
{
    internal Draggable(GameObject owner, ulong lifetimeToken = 0) : base(owner, 25, lifetimeToken) { }
    /// @brief 現在ドラッグされているか。
    [ApiContract(Call = "read")]
    public bool IsDragging() => WidgetUI().IsDragging();
    /// @brief 直前のフレームでドロップされたか。1 フレームだけ true になる。
    [ApiContract(Call = "read")]
    public bool WasDropped() => WidgetUI().WasDropped();
    /// @brief 直近にドロップを受け付けた UI 要素を返す。受け皿が無ければ null。
    [ApiContract(Call = "read")]
    public GameObject? GetDropTarget() => WidgetUI().GetDropTarget();
}
