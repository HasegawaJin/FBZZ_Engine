/// @file    IScriptComponentLookup.cs
/// @brief   Component 検索の内部契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

internal interface IScriptComponentLookup
{
    Component[] GetComponents(ScriptExecutionScope scope, GameObject target, Type type);
    Component? GetComponent(ScriptExecutionScope scope, GameObject target, Type type)
    {
        Component[] values = GetComponents(scope, target, type);
        return values.Length == 0 ? null : values[0];
    }
    CollectionReadResult GetComponents<T>(ScriptExecutionScope scope, GameObject target, Span<T?> output) where T : Component
    {
        Component[] values = GetComponents(scope, target, typeof(T));
        if (output.Length < values.Length) return new(values.Length, 0);
        for (int index = 0; index < values.Length; index++) output[index] = (T)values[index];
        return new(values.Length, values.Length);
    }
}
