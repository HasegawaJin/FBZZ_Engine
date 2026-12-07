/// @file    OwnerServiceCall.cs
/// @brief   所有者寿命を検証して native サービスを呼ぶ内部ヘルパー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note pool や Type を保持せず、現在の callback と所有者寿命を同期検証する。
internal static class OwnerServiceCall
{
    /// @brief 契約 (ManagedServiceSelectors.inl) が宣言する selector を名前で呼ぶ。サービス番号・素の番号・読み取りかは selector の型と値から決まる。
    internal static NativeServiceResult Invoke<TSelector>(GameObject owner, TSelector selector, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text, GameObject? related = null) where TSelector : unmanaged, Enum
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return Invoke(owner, service, number, read, integer, values, text, related);
    }
    internal static NativeServiceResult Invoke(GameObject owner, uint service, uint method, bool readOnly, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text, GameObject? related)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (owner.SceneLifetime != scope.SceneLifetime || !scope.Bridge.IsAlive(scope, owner.ObjectId))
            throw new InvalidOperationException("The service owner lifetime has expired.");
        foreach (float value in values) if (!float.IsFinite(value)) throw new ArgumentOutOfRangeException(nameof(values));
        foreach (string value in text) ArgumentNullException.ThrowIfNull(value);
        if (related is not null && related.SceneLifetime != scope.SceneLifetime)
            throw new InvalidOperationException("The reference belongs to another scene.");
        return scope.Bridge.InvokeService(scope, owner.ObjectId, service, method, integer, values, text, related, readOnly);
    }
}
