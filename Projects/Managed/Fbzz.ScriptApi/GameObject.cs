/// @file    GameObject.cs
/// @brief   GameObject の保持可能な非所有参照。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note GUID は保存用、ObjectId は解決時の Scene / Entity 寿命に属する。同じ GUID の再生成で旧参照を復活させない。
public sealed partial class GameObject
{
    internal GameObject(ulong objectId, ulong sceneLifetime, string guid)
    { ObjectId = objectId; SceneLifetime = sceneLifetime; Guid = guid; Transform = new Transform(this); }
    internal ulong ObjectId { get; }
    internal ulong SceneLifetime { get; }
    internal string Guid { get; }
    /// @brief この GameObject の Transform。
    public Transform Transform { get; }
    UI? m_ui;
    ScriptAudio? m_audio;
    Dictionary<uint, Component>? m_nativeComponents;
    /// @note この所有者を対象に UI サービスを照会する。個々の widget の寿命は型付き Component で扱う。
    public UI UI => m_ui ??= new UI(this);
    /// @brief この GameObject を対象にしたオーディオサービス。
    public ScriptAudio Audio => m_audio ??= new ScriptAudio(this);
    /// @brief GameObject の名前。現在の callback の scope で Engine から読み出す。
    public string Name => ScriptApiRuntime.RequireScope().Bridge.GetObjectName(ScriptApiRuntime.RequireScope(), ObjectId);
    /// @brief この GameObject が現在の Scene で有効なら true。破棄済み・失効した参照は false。
    [ApiContract(Failure = "false_for_unresolved_or_expired_identity; invalid_callback_scope_throws")]
    public bool IsAlive
   {
        get
        {
            ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
            return scope.Bridge.IsAlive(scope, ObjectId);
        }
    }
    /// @return ScriptEntry 順の最初の型一致。未検出・Missing・失効対象は null。
    [ApiContract(Failure = "null_when_no_matching_component; unsupported_type_or_invalid_scope_throws", Call = "read", AccessCondition = "native_component_generic_argument", ConditionalCall = "query")]
    public T? GetComponent<T>() where T : Component
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        Type type = typeof(T);
        if (type == typeof(Component)) throw new NotSupportedException("Heterogeneous Component lookup is not exposed.");
        if (type == typeof(Transform)) return IsAlive ? (T)(Component)Transform : null;
        uint kind = NativeComponentFactory.GetKind(type);
        if (kind != uint.MaxValue)
            return (T?)NativeComponent(type, kind, scope);
        if (!typeof(Script).IsAssignableFrom(type)) throw new NotSupportedException("This native Component facade is not exposed.");
        return (T?)scope.Components.GetComponent(scope, this, type);
    }
    /// @note 通常配列を返す。enabled / 開始済み / faulted は取得条件にしない。
    [ApiContract(Failure = "empty_when_no_matching_component; ScriptEntry_order; unsupported_type_or_invalid_scope_throws", Call = "read", AccessCondition = "native_component_generic_argument", ConditionalCall = "query")]
    public T[] GetComponents<T>() where T : Component
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (typeof(T) == typeof(Component)) throw new NotSupportedException("Heterogeneous Component lookup is not exposed.");
        if (typeof(T) == typeof(Transform)) return IsAlive ? [(T)(Component)Transform] : [];
        uint kind = NativeComponentFactory.GetKind(typeof(T));
        if (kind != uint.MaxValue)
        {
            T? value = (T?)NativeComponent(typeof(T), kind, scope);
            return value is null ? [] : [value];
        }
        if (!typeof(Script).IsAssignableFrom(typeof(T))) throw new NotSupportedException("This native Component facade is not exposed.");
        Component[] values = scope.Components.GetComponents(scope, this, typeof(T));
        T[] typed = new T[values.Length];
        for (int index = 0; index < values.Length; index++) typed[index] = (T)values[index];
        return typed;
    }
    /// @note 型照合 cache の初回構築後は集合の一時配列を確保しない。全件の count と copy に user callback を挟まない。
    /// @return 不足時は Required と Written=0、output は未変更。成功時は全件を書き、未使用の末尾を保持する。
    [ApiContract(Call = "read", AccessCondition = "native_component_generic_argument", ConditionalCall = "query", Summary = "Copies every matching component into caller storage. After type-cache warmup no temporary collections are allocated; insufficient capacity reports Required and Written=0 without changing output.", Failure = "insufficient_capacity_returns_required_and_written_zero_without_output_changes")]
    public CollectionReadResult GetComponents<T>(Span<T?> output) where T : Component
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        Type type = typeof(T);
        if (type == typeof(Component)) throw new NotSupportedException("Heterogeneous Component lookup is not exposed.");
        if (type == typeof(Transform) || NativeComponentFactory.GetKind(type) != uint.MaxValue)
        {
            T? value = GetComponent<T>();
            int count = value is null ? 0 : 1;
            if (output.Length < count) return new(count, 0);
            if (count != 0) output[0] = value;
            return new(count, count);
        }
        if (!typeof(Script).IsAssignableFrom(type)) throw new NotSupportedException("This native Component facade is not exposed.");
        return scope.Components.GetComponents(scope, this, output);
    }
    Component? NativeComponent(Type type, uint kind, ScriptExecutionScope scope)
    {
        if (SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The Component belongs to another scene.");
        ulong lifetime = scope.Bridge.ReadComponentLifetime(scope, ObjectId, kind);
        if (lifetime == 0) { m_nativeComponents?.Remove(kind); return null; }
        m_nativeComponents ??= new();
        if (m_nativeComponents.TryGetValue(kind, out Component? existing)
            && NativeComponentFactory.Lifetime(existing) == lifetime) return existing;
        Component? value = NativeComponentFactory.Create(type, this, lifetime);
        if (value is not null) m_nativeComponents[kind] = value;
        return value;
    }
    /// @note 各 names は直下の実体名。空経路・空要素・複数一致を拒否し、未検出は false と null。
    [ApiContract(Failure = "false_and_null_when_missing; empty_path_empty_segment_or_ambiguous_match_throws", Call = "read")]
    public bool TryFindChild(ReadOnlySpan<string> names, [NotNullWhen(true)] out GameObject? child, bool includeInactive = true)
    {
        if (names.IsEmpty) throw new ArgumentException("Child path must contain at least one name.", nameof(names));
        foreach (string name in names) ArgumentException.ThrowIfNullOrEmpty(name);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        child = scope.Bridge.FindChild(scope, ObjectId, names, includeInactive);
        return child is not null;
    }

    /// @note Play の同期 callback で既存破棄キューへ要求する。delay は秒、寿命は Cleanup まで維持する。
    /// @return 失効した対象は false。要求済みでも即時に参照を失効させない。
    [ApiContract(ParameterUnits = new[] { "delay=s" }, Failure = "false_for_expired_target; invalid_delay_or_scope_throws; destruction_is_queued_until_Cleanup")]
    public bool Destroy(float delay = 0f)
    {
        if (!float.IsFinite(delay) || delay < 0f) throw new ArgumentOutOfRangeException(nameof(delay));
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The target belongs to another scene.");
        return scope.Bridge.DestroyObject(scope, ObjectId, delay);
    }
}
