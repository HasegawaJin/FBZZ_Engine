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

/// @brief スクロール領域の型付き facade。
public sealed class ScrollView : NativeComponent
{
    internal ScrollView(GameObject owner, ulong lifetimeToken = 0) : base(owner, 22, lifetimeToken) { }
    /// @brief 現在のスクロール位置を返す。
    [ApiContract(Call = "read")]
    public Vector2 GetScrollPosition() => WidgetUI().GetScrollPosition();
    /// @brief スクロール位置を設定する。
    /// @param position 新しいスクロール位置。
    public void SetScrollPosition(Vector2 position) => WidgetUI().SetScrollPosition(position);
    /// @brief スクロールさせる内容の大きさを設定する。
    /// @param size 内容の大きさ。
    public void SetScrollContentSize(Vector2 size) => WidgetUI().SetScrollContentSize(size);
    /// @brief 直近の UI 更新でスクロール位置が変わったか。
    [ApiContract(Call = "read")]
    public bool WasScrollChanged() => WidgetUI().WasScrollChanged();
}
