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

public sealed class UIText : NativeComponent
{
    internal UIText(GameObject owner, ulong lifetimeToken = 0) : base(owner, 11, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsTextEnabled() => WidgetUI().IsTextEnabled();
    [ApiContract(Call = "read")]
    public string GetText() => WidgetUI().GetText();
    [ApiContract(Call = "read")]
    public Vector4 GetTextColor() => WidgetUI().GetTextColor();
    public void SetText(string text) => WidgetUI().SetText(text);
    public void SetTextColor(Vector4 color) => WidgetUI().SetTextColor(color);
    public void SetTextEnabled(bool enabled) => WidgetUI().SetTextEnabled(enabled);
    public void SetVisibleCharacters(int count) => WidgetUI().SetVisibleCharacters(count);
    [ApiContract(Call = "read")]
    public int GetVisibleCharacters() => WidgetUI().GetVisibleCharacters();
    [ApiContract(Call = "read")]
    public int GetCharacterCount() => WidgetUI().GetCharacterCount();
}
