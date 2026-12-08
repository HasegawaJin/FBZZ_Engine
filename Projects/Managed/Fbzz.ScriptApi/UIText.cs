/// @file    UIText.cs
/// @brief   UIText の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief 文字表示の型付き facade。
public sealed class UIText : NativeComponent
{
    internal UIText(GameObject owner, ulong lifetimeToken = 0) : base(owner, 11, lifetimeToken) { }
    /// @brief 文字表示が有効か。
    [ApiContract(Call = "read")]
    public bool IsTextEnabled() => WidgetUI().IsTextEnabled();
    /// @brief 表示している文字列。UIText が無ければ空。
    [ApiContract(Call = "read")]
    public string GetText() => WidgetUI().GetText();
    /// @brief 文字の色 (RGBA)。UIText が無ければ白。
    [ApiContract(Call = "read")]
    public Vector4 GetTextColor() => WidgetUI().GetTextColor();
    /// @brief 表示する文字列を設定する。
    /// @param text 新しい文字列。
    public void SetText(string text) => WidgetUI().SetText(text);
    /// @brief 文字の色を設定する。
    /// @param color RGBA。
    public void SetTextColor(Vector4 color) => WidgetUI().SetTextColor(color);
    /// @brief 文字表示の有効・無効を切り替える。
    /// @param enabled true で有効。
    public void SetTextEnabled(bool enabled) => WidgetUI().SetTextEnabled(enabled);
    /// @brief 先頭から表示する文字数を設定する。台詞の送りなどに使う。
    /// @param count 表示する文字数。
    public void SetVisibleCharacters(int count) => WidgetUI().SetVisibleCharacters(count);
    /// @brief 先頭から表示している文字数。
    [ApiContract(Call = "read")]
    public int GetVisibleCharacters() => WidgetUI().GetVisibleCharacters();
    /// @brief 文字列の全文字数。
    [ApiContract(Call = "read")]
    public int GetCharacterCount() => WidgetUI().GetCharacterCount();
}
