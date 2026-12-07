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

public sealed class TextField : NativeComponent
{
    internal TextField(GameObject owner, ulong lifetimeToken = 0) : base(owner, 23, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public string GetFieldText() => WidgetUI().GetFieldText();
    public void SetFieldText(string text) => WidgetUI().SetFieldText(text);
    [ApiContract(Call = "read")]
    public bool WasFieldChanged() => WidgetUI().WasFieldChanged();
    [ApiContract(Call = "read")]
    public bool WasSubmitted() => WidgetUI().WasSubmitted();
    [ApiContract(Call = "read")]
    public bool IsFieldFocused() => WidgetUI().IsFieldFocused();
    public void SetFieldFocused(bool focused) => WidgetUI().SetFieldFocused(focused);
}
