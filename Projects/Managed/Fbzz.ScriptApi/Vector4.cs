/// @file    Vector4.cs
/// @brief   4 次元の値型。色では W を alpha として扱う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @note 色では W が alpha。HDR RGB を丸めない。
public readonly struct Vector4
{
    /// @brief 成分から作る。
    /// @param x X 成分。
    /// @param y Y 成分。
    /// @param z Z 成分。
    /// @param w W 成分。色では alpha。
    public Vector4(float x, float y, float z, float w) { X = x; Y = y; Z = z; W = w; }
    /// @brief X 成分。色では R。
    public float X { get; }
    /// @brief Y 成分。色では G。
    public float Y { get; }
    /// @brief Z 成分。色では B。
    public float Z { get; }
    /// @brief W 成分。色では alpha。
    public float W { get; }
}
