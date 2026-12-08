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
    /// @brief 参照が同一なら true。派生型は同一対象の判定へ上書きできる。
    public override bool Equals(object? other) => ReferenceEquals(this, other);
    /// @brief 参照に基づくハッシュ値。
    public override int GetHashCode() => RuntimeHelpers.GetHashCode(this);
    /// @brief Equals による比較。null 同士は等しい。
    public static bool operator ==(Component? left, Component? right)
        => ReferenceEquals(left, right) || left is not null && left.Equals(right);
    /// @brief operator == の否定。
    public static bool operator !=(Component? left, Component? right) => !(left == right);
    internal ScriptBinding? Binding { get; set; }
    /// @brief この Component が属する GameObject。
    /// @throws InvalidOperationException コンストラクター中など、Engine API が使えない時。
    public virtual GameObject GameObject => RequireBinding().GameObject;
    /// @brief 属する GameObject の Transform。
    public Transform Transform => GameObject.Transform;
    /// @brief 現在の callback から見て、この Component と所有 GameObject が有効なら true。コード世代・Scene 寿命が変わった場合や対象が破棄された場合は false。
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
    /// @brief 同じ GameObject から型 T の Component を取得する。
    /// @return 最初に一致したもの。無ければ null。
    [ApiContract(Failure = "null_when_no_matching_component; unsupported_type_or_invalid_scope_throws", Call = "read", AccessCondition = "native_component_generic_argument", ConditionalCall = "query")]
    public T? GetComponent<T>() where T : Component => GameObject.GetComponent<T>();
    /// @brief 同じ GameObject から型 T の Component をすべて取得する。
    /// @return ScriptEntry 順の配列。無ければ空。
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
