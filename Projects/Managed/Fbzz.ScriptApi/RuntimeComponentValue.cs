/// @file    RuntimeComponentValue.cs
/// @brief   Component facade が共有する内部の値検証ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Globalization;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Text;

namespace Fbzz;

internal static class RuntimeComponentValue
{
    internal static T ReadEnum<T>(NativeServiceResult result) where T : struct, Enum
    {
        T value = (T)Enum.ToObject(typeof(T), result.Int32);
        return Enum.IsDefined(value) ? value : throw new InvalidOperationException("Invalid native Component enum response.");
    }
    internal static int EnumValue<T>(T value) where T : struct, Enum
    {
        if (!Enum.IsDefined(value)) throw new ArgumentOutOfRangeException(nameof(value));
        return Convert.ToInt32(value, CultureInfo.InvariantCulture);
    }
}
