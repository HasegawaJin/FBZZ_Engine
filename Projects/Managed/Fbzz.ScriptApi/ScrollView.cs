/// @file    ScrollView.cs
/// @brief   ScrollView の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public sealed class ScrollView : NativeComponent
{
    internal ScrollView(GameObject owner, ulong lifetimeToken = 0) : base(owner, 22, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public Vector2 GetScrollPosition() => WidgetUI().GetScrollPosition();
    public void SetScrollPosition(Vector2 position) => WidgetUI().SetScrollPosition(position);
    public void SetScrollContentSize(Vector2 size) => WidgetUI().SetScrollContentSize(size);
    [ApiContract(Call = "read")]
    public bool WasScrollChanged() => WidgetUI().WasScrollChanged();
}
