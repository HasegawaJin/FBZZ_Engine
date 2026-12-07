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
    public Vector4(float x, float y, float z, float w) { X = x; Y = y; Z = z; W = w; }
    public float X { get; }
    public float Y { get; }
    public float Z { get; }
    public float W { get; }
}
