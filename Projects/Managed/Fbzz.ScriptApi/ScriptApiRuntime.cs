/// @file    ScriptApiRuntime.cs
/// @brief   現在の callback スコープを保持する内部ランタイム。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

internal static class ScriptApiRuntime
{
    [ThreadStatic]
    internal static ScriptExecutionScope? Current;
    [ThreadStatic]
    static ulong s_lastScopeIdentity;
    /// @note The per-thread identity is never reset, reused or silently wrapped, including after generation reload.
    internal static ulong NextScopeIdentity()
    {
        if (s_lastScopeIdentity == ulong.MaxValue) throw new InvalidOperationException("Host callback scope identities are exhausted.");
        return ++s_lastScopeIdentity;
    }
    /// @note Compare the complete immutable callback witness; equal user/native IDs alone cannot make a newly constructed scope current.
    internal static bool IsSameScope(ScriptExecutionScope? first, ScriptExecutionScope? second)
    {
        if (first is not ScriptExecutionScope left) return second is null;
        return second is ScriptExecutionScope right && left.Identity != 0 && left.Identity == right.Identity
            && left.ThreadId == right.ThreadId && left.Generation == right.Generation && left.InstanceId == right.InstanceId
            && left.OwnerId == right.OwnerId && left.CallId == right.CallId && left.SceneLifetime == right.SceneLifetime
            && left.Callback == right.Callback && ReferenceEquals(left.Bridge, right.Bridge)
            && ReferenceEquals(left.Components, right.Components) && ReferenceEquals(left.Gizmos, right.Gizmos);
    }
    internal static ScriptExecutionScope RequireScope(ScriptBinding? receiver = null)
    {
        ScriptExecutionScope scope = Current ?? throw new InvalidOperationException("Engine API requires a live Host callback.");
        if (scope.Identity == 0 || scope.ThreadId != Environment.CurrentManagedThreadId || scope.CallId == 0)
            throw new InvalidOperationException("Engine API requires the current callback thread.");
        if (ScriptLifecycleContract.GetExecutionPolicy(scope.Callback) == "no_engine_api")
            throw new InvalidOperationException($"{scope.Callback} does not permit Engine API access; update managed data only.");
        if (receiver is not null && (!receiver.Active || receiver.Generation != scope.Generation || receiver.GameObject.SceneLifetime != scope.SceneLifetime))
            throw new InvalidOperationException("The receiver belongs to a retired generation or another scene.");
        return scope;
    }
}
