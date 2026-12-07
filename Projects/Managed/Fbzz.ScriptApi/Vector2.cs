/// @file    Vector2.cs
/// @brief   2 次元の設定保存対応の値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @note 設定保存にも対応する値型。座標系と単位は各サービスの契約に従う。
public readonly struct Vector2
{
    public Vector2(float x, float y) { X = x; Y = y; }
    public float X { get; }
    public float Y { get; }
    public static Vector2 ZERO => new(0f, 0f);
}
