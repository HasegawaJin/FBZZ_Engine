/// @file    ScriptExecutionScope.cs
/// @brief   1 回の callback 識別を持つ内部の不変値。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note An immutable value carries one non-reusable callback identity; retaining a copy never grants authority to a later callback.
internal readonly struct ScriptExecutionScope
{
    internal ScriptExecutionScope(IScriptNativeBridge bridge, IScriptComponentLookup components, ulong generation, ulong instanceId, ulong ownerId, ulong callId, ulong sceneLifetime, ScriptCallback callback)
    { Bridge = bridge; Components = components; Generation = generation; InstanceId = instanceId; OwnerId = ownerId; CallId = callId; SceneLifetime = sceneLifetime; Callback = callback; ThreadId = Environment.CurrentManagedThreadId; Identity = ScriptApiRuntime.NextScopeIdentity(); }
    internal ulong Identity { get; }
    internal IScriptNativeBridge Bridge { get; }
    internal IScriptComponentLookup Components { get; }
    internal ulong Generation { get; }
    internal ulong InstanceId { get; }
    internal ulong OwnerId { get; }
    internal ulong CallId { get; }
    internal ulong SceneLifetime { get; }
    internal ScriptCallback Callback { get; }
    internal int ThreadId { get; }
    internal GizmoDrawContext? Gizmos { get; init; }
}
