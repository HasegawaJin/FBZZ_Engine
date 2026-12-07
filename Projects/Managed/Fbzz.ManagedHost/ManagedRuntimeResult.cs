/// @file    ManagedRuntimeResult.cs
/// @brief   Host runtime 操作の状態とメッセージを返す結果型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Buffers;
using System.Text;
using System.Text.Json;
using Fbzz;
using System.Collections;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;
namespace Fbzz.ManagedHost;

public sealed record ManagedRuntimeResult(BridgeStatus Status, string Message = "")
{
    public bool Success => Status == BridgeStatus.OK;
}
