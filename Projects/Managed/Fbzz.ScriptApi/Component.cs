/// @file    Component.cs
/// @brief   Script と native facade に共通する Component 基底型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Runtime.CompilerServices;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note Script 実体はコード世代、native facade は対象の寿命に属する。
public abstract class Component
{
    public override bool Equals(object? other) => ReferenceEquals(this, other);
    public override int GetHashCode() => RuntimeHelpers.GetHashCode(this);
    public static bool operator ==(Component? left, Component? right)
        => ReferenceEquals(left, right) || left is not null && left.Equals(right);
    public static bool operator !=(Component? left, Component? right) => !(left == right);
    internal ScriptBinding? Binding { get; set; }
    public virtual GameObject GameObject => RequireBinding().GameObject;
    public Transform Transform => GameObject.Transform;
    public virtual bool IsAlive
    {
        get
        {
            if (Binding is not ScriptBinding binding || !binding.Active) return false;
            ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
            return binding.Generation == scope.Generation && binding.GameObject.SceneLifetime == scope.SceneLifetime
                && scope.Bridge.IsAlive(scope, binding.GameObject.ObjectId);
        }
    }
    [ApiContract(Failure = "null_when_no_matching_component; unsupported_type_or_invalid_scope_throws", Call = "read", AccessCondition = "native_component_generic_argument", ConditionalCall = "query")]
    public T? GetComponent<T>() where T : Component => GameObject.GetComponent<T>();
    [ApiContract(Failure = "empty_when_no_matching_component; ScriptEntry_order; unsupported_type_or_invalid_scope_throws", Call = "read", AccessCondition = "native_component_generic_argument", ConditionalCall = "query")]
    public T[] GetComponents<T>() where T : Component => GameObject.GetComponents<T>();
    /// @return 不足時は Required と Written=0、output は未変更。成功時は全件を書き、未使用の末尾を保持する。
    [ApiContract(Call = "read", AccessCondition = "native_component_generic_argument", ConditionalCall = "query", Summary = "Copies every matching component into caller storage. After type-cache warmup no temporary collections are allocated; insufficient capacity reports Required and Written=0 without changing output.", Failure = "insufficient_capacity_returns_required_and_written_zero_without_output_changes")]
    public CollectionReadResult GetComponents<T>(Span<T?> output) where T : Component => GameObject.GetComponents(output);
    internal ScriptBinding RequireBinding()
    {
        ScriptBinding binding = Binding ?? throw new InvalidOperationException("Engine API is unavailable during script construction.");
        ScriptApiRuntime.RequireScope(binding);
        return binding;
    }
}
