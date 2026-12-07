/// @file    IScriptDataAssetNativeBridge.cs
/// @brief   DataAsset の stream 読み取りを native へ依頼する内部契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System.IO;
using System.Text;
using Fbzz;
using System;
using System.Collections.Generic;
using System.Linq;
using System.Buffers;
using System.Text.Json;
using System.Collections;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

internal interface IScriptDataAssetNativeBridge
{
    string? ReadDataAsset(ScriptExecutionScope scope, string reference);
    Stream? OpenDataAssetStream(ScriptExecutionScope scope, string reference)
    { string? json = ReadDataAsset(scope, reference); return json is null ? null : new MemoryStream(Encoding.UTF8.GetBytes(json), writable: false); }
}
