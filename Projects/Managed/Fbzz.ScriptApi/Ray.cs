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

/// @brief 原点と方向で表す半直線。
public readonly struct Ray
{
    /// @brief 原点と方向から作る。方向は正規化しない。
    /// @param origin 原点。
    /// @param direction 方向。
    public Ray(Vector3 origin, Vector3 direction) { Origin = origin; Direction = direction; }
    /// @brief 半直線の原点。
    public Vector3 Origin { get; }
    /// @brief 半直線の方向。
    public Vector3 Direction { get; }
    internal static Ray From(NativeServiceResult result)
    {
        if (result.ValueCount != 6) throw new InvalidOperationException("Invalid native Ray response.");
        return new(new(result.Value(0), result.Value(1), result.Value(2)), new(result.Value(3), result.Value(4), result.Value(5)));
    }
}
