/// @file    TextField.cs
/// @brief   TextField の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief 文字入力欄の型付き facade。
public sealed class TextField : NativeComponent
{
    internal TextField(GameObject owner, ulong lifetimeToken = 0) : base(owner, 23, lifetimeToken) { }
    /// @brief 入力欄の現在の文字列を返す。
    [ApiContract(Call = "read")]
    public string GetFieldText() => WidgetUI().GetFieldText();
    /// @brief 入力欄の文字列を設定する。
    /// @param text 新しい文字列。
    public void SetFieldText(string text) => WidgetUI().SetFieldText(text);
    /// @brief 直近の UI 更新で文字列が変わったか。
    [ApiContract(Call = "read")]
    public bool WasFieldChanged() => WidgetUI().WasFieldChanged();
    /// @brief 直近の UI 更新で入力が確定されたか。
    [ApiContract(Call = "read")]
    public bool WasSubmitted() => WidgetUI().WasSubmitted();
    /// @brief 入力欄にフォーカスがあるか。
    [ApiContract(Call = "read")]
    public bool IsFieldFocused() => WidgetUI().IsFieldFocused();
    /// @brief 入力欄のフォーカスを設定する。
    /// @param focused true でフォーカスを与える。
    public void SetFieldFocused(bool focused) => WidgetUI().SetFieldFocused(focused);
}
