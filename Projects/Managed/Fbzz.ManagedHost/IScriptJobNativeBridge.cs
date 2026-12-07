/// @file    IScriptJobNativeBridge.cs
/// @brief   owner ごとの job を native scheduler へ依頼する内部契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using Fbzz;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Buffers;
using System.Text;
using System.Text.Json;
using System.Collections;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

internal interface IScriptJobNativeBridge
{
    void RegisterJob(ScriptExecutionScope scope, ulong receiver, ulong token, float delay, float interval, uint kind, bool unscaled, JobEase ease, float from, float to);
    void CancelJob(ScriptExecutionScope scope, ulong receiver, ulong token);
    void CancelOwner(ScriptExecutionScope scope, ulong receiver);
    void SubscribeEvent(ScriptExecutionScope scope, ulong receiver, ulong token, string channel);
    void PublishEvent(ScriptExecutionScope scope, string channel, string json);
    GameObject ResolveEventReference(ScriptExecutionScope scope, string guid);
}
