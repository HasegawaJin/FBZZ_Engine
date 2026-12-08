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

/// @brief 件数が可変のコレクションを呼び出し側の領域へ読み出した結果。
/// @param Required 全件の数。出力先の容量が足りなくても打ち切らない。
/// @param Written 実際に書き出した件数。容量が足りないときは 0。
/// @note 容量不足時は Written=0、呼出元の出力は未変更。Required は全件数で打ち切らない。
public readonly record struct CollectionReadResult(int Required, int Written)
{
    /// @brief 全件を書き出せたか。Required と Written が一致すれば true。
    public bool Complete => Required == Written;
}
