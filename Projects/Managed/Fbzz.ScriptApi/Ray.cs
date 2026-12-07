/// @file    Ray.cs
/// @brief   原点と方向を持つ光線の値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

public readonly struct Ray
{
    public Ray(Vector3 origin, Vector3 direction) { Origin = origin; Direction = direction; }
    public Vector3 Origin { get; }
    public Vector3 Direction { get; }
    internal static Ray From(NativeServiceResult result)
    {
        if (result.ValueCount != 6) throw new InvalidOperationException("Invalid native Ray response.");
        return new(new(result.Value(0), result.Value(1), result.Value(2)), new(result.Value(3), result.Value(4), result.Value(5)));
    }
}
