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

/// @brief ドラッグ元からのドロップを受ける DropTarget の型付き facade。
public sealed class DropTarget : NativeComponent
{
    internal DropTarget(GameObject owner, ulong lifetimeToken = 0) : base(owner, 26, lifetimeToken) { }
    /// @brief ドロップを受け取った直後か。1 フレームだけ true になる。
    [ApiContract(Call = "read")]
    public bool WasReceived() => WidgetUI().WasReceived();
    /// @brief 直近に受け入れたドロップのドラッグ元を返す。無ければ null。
    [ApiContract(Call = "read")]
    public GameObject? GetReceivedFrom() => WidgetUI().GetReceivedFrom();
    /// @brief 直近に受け入れたドロップの payload (ドラッグ元が持つ識別子) を返す。無ければ空文字。
    [ApiContract(Call = "read")]
    public string GetReceivedPayload() => WidgetUI().GetReceivedPayload();
    /// @brief ドラッグ中の要素がこの上にあるか。見た目を変える側が読む。
    [ApiContract(Call = "read")]
    public bool IsDropHovered() => WidgetUI().IsDropHovered();
}
