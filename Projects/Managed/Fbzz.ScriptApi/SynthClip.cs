/// @file    SynthClip.cs
/// @brief   合成音資源のハンドル値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @note ハンドル非零は生成成功を示す。操作時は Scene・Script 世代・所有者を再照合し、Release/Play 終了後は再利用しない。
public readonly struct SynthClip
{
    internal SynthClip(long handle) { Handle = handle; }
    internal long Handle { get; }
    /// @brief 合成に成功したハンドルか。解放した後や Play の終了後は再利用できない。
    public bool IsValid => Handle != 0;
}
