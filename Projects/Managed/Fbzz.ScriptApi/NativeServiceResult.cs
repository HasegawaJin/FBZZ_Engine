/// @file    NativeServiceResult.cs
/// @brief   Host bridge が返す native サービス応答の値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note Host bridge 用の値応答。Engine の所有 pointer を含めない。
public readonly struct NativeServiceResult
{
    /// @brief 値・文字列・整数・GameObject 参照から応答を作る。
    /// @param values 数値応答。9 個以上でも保持できる。
    /// @param text 文字列応答。
    /// @param integer 整数応答 (flag は 0 / 1)。
    /// @param gameObject 返された GameObject 参照。無ければ null。
    public NativeServiceResult(float[] values, string[] text, long integer, GameObject? gameObject)
        : this(values.AsSpan(), text, integer, gameObject) { }
    /// @note 小さい値応答は inline に所有し、借用 packet や pool の記憶域を保持しない。
    internal NativeServiceResult(ReadOnlySpan<float> values, string[] text, long integer, GameObject? gameObject, float[]? ownedValues = null)
    {
        ValueCount = values.Length;
        m_values = values.Length > 8 ? ownedValues ?? values.ToArray() : null;
        m_0 = values.Length > 0 ? values[0] : 0f; m_1 = values.Length > 1 ? values[1] : 0f;
        m_2 = values.Length > 2 ? values[2] : 0f; m_3 = values.Length > 3 ? values[3] : 0f;
        m_4 = values.Length > 4 ? values[4] : 0f; m_5 = values.Length > 5 ? values[5] : 0f;
        m_6 = values.Length > 6 ? values[6] : 0f; m_7 = values.Length > 7 ? values[7] : 0f;
        Text = text; Integer = integer; GameObject = gameObject;
    }
    /// @note 9 個以上の数値を返す場合の所有配列。呼び出しに使った一時バッファには依存しない。
    readonly float[]? m_values;
    /// @note 8 個までの戻り値はこの構造体に直接保持し、短いベクトルなどの取得ごとに配列を確保せずに済ませる。
    readonly float m_0, m_1, m_2, m_3, m_4, m_5, m_6, m_7;
    /// @return 呼出元が保持できる通常配列。小さい inline 応答は、この明示的な配列投影時にだけ確保する。
    public float[] Values
    {
        get
        {
            if (m_values is not null) return m_values;
            if (ValueCount == 0) return [];
            float[] result = new float[ValueCount];
            for (int index = 0; index < result.Length; index++) result[index] = Value(index);
            return result;
        }
    }
    internal int ValueCount { get; }
    internal float Value(int index)
    {
        if ((uint)index >= (uint)ValueCount) throw new ArgumentOutOfRangeException(nameof(index));
        if (m_values is not null) return m_values[index];
        return index switch { 0 => m_0, 1 => m_1, 2 => m_2, 3 => m_3, 4 => m_4, 5 => m_5, 6 => m_6, _ => m_7 };
    }
    /// @brief 応答に含まれる文字列。
    public string[] Text { get; }
    /// @brief 応答に含まれる整数値。bool は 0 / 1、列挙値は番号で返る。
    public long Integer { get; }
    /// @brief 応答に含まれる GameObject 参照。無ければ null。
    public GameObject? GameObject { get; }
    internal float Scalar => ValueCount == 1 ? Value(0) : throw new InvalidOperationException("Invalid native scalar response.");
    internal bool Flag => Integer switch { 0 => false, 1 => true, _ => throw new InvalidOperationException("Invalid native flag response.") };
    internal int Int32 => checked((int)Integer);
    internal string String => Text.Length == 1 ? Text[0] : throw new InvalidOperationException("Invalid native string response.");
    internal Vector2 Vector2 => ValueCount == 2 ? new(Value(0), Value(1)) : throw new InvalidOperationException("Invalid native Vector2 response.");
    internal Vector3 Vector3 => ValueCount == 3 ? new(Value(0), Value(1), Value(2)) : throw new InvalidOperationException("Invalid native Vector3 response.");
    internal Vector4 Vector4 => ValueCount == 4 ? new(Value(0), Value(1), Value(2), Value(3)) : throw new InvalidOperationException("Invalid native Vector4 response.");
    internal Quaternion Quaternion => ValueCount == 4 ? new(Value(0), Value(1), Value(2), Value(3)) : throw new InvalidOperationException("Invalid native Quaternion response.");
}
