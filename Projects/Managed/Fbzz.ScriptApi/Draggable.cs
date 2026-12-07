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

public sealed class Draggable : NativeComponent
{
    internal Draggable(GameObject owner, ulong lifetimeToken = 0) : base(owner, 25, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsDragging() => WidgetUI().IsDragging();
    [ApiContract(Call = "read")]
    public bool WasDropped() => WidgetUI().WasDropped();
    [ApiContract(Call = "read")]
    public GameObject? GetDropTarget() => WidgetUI().GetDropTarget();
}
