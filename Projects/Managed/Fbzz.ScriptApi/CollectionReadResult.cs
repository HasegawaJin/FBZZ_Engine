/// @file    CollectionReadResult.cs
/// @brief   コレクション読み取りの必要件数と書込件数を返す値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @note 容量不足時は Written=0、呼出元の出力は未変更。Required は全件数で打ち切らない。
public readonly record struct CollectionReadResult(int Required, int Written)
{
    public bool Complete => Required == Written;
}
