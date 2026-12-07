/// @file    DropTarget.cs
/// @brief   DropTarget の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public sealed class DropTarget : NativeComponent
{
    internal DropTarget(GameObject owner, ulong lifetimeToken = 0) : base(owner, 26, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool WasReceived() => WidgetUI().WasReceived();
    [ApiContract(Call = "read")]
    public GameObject? GetReceivedFrom() => WidgetUI().GetReceivedFrom();
    [ApiContract(Call = "read")]
    public string GetReceivedPayload() => WidgetUI().GetReceivedPayload();
    [ApiContract(Call = "read")]
    public bool IsDropHovered() => WidgetUI().IsDropHovered();
}
