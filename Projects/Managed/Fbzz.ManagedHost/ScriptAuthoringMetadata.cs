/// @file    ScriptAuthoringMetadata.cs
/// @brief   型付きの必須 Component と既定実行順を constructor 無しで取得する。
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using Fbzz;

namespace Fbzz.ManagedHost;

public sealed partial class ScriptTypeDescriptor
{
    public IReadOnlyList<Type> RequiredComponentTypes { get; }
    public int ExecutionOrder { get; }
    internal IReadOnlyList<string> NativeRequiredComponentNames { get; }
}

internal static class ScriptAuthoringMetadata
{
    internal static Type[] Requirements(Type type) => type.GetCustomAttributes<RequireComponentAttribute>(true)
        .SelectMany(static attribute => attribute.Types ?? []).Where(static value => value is not null).Distinct().ToArray();
    internal static IEnumerable<string> Validate(Type type, bool asset)
    {
        RequireComponentAttribute[] attributes = type.GetCustomAttributes<RequireComponentAttribute>(true).ToArray();
        if (asset && (attributes.Length != 0 || type.IsDefined(typeof(ExecutionOrderAttribute), true)))
            yield return "RequireComponent and ExecutionOrder are only supported on Script classes.";
        foreach (RequireComponentAttribute attribute in attributes) {
            if (attribute.Types is null || attribute.Types.Length == 0) { yield return "RequireComponent requires at least one Component type."; continue; }
            foreach (Type? required in attribute.Types)
                if (required is null || required.ContainsGenericParameters || required == typeof(Script)
                    || (NativeComponentFactory.GetKind(required) == uint.MaxValue
                        && (!typeof(Script).IsAssignableFrom(required) || required.Assembly != type.Assembly)))
                    yield return $"Unsupported required Component type: {required?.FullName ?? "null"}.";
        }
    }
    /// @brief facade 型に対応する C++ の Component 型名を返す。Transform・UI・未対応の型は null。
    /// @note 名前表は ManagedNativeComponentKinds.inl から生成した NativeComponentFactory にある。
    internal static string? NativeName(Type type) => NativeComponentFactory.NativeName(NativeComponentFactory.GetKind(type));
}

public sealed partial class ManagedScriptRuntime
{
    readonly Dictionary<(ulong Generation, ulong Object, ulong Lifetime), Dictionary<string, ScriptInstance>> m_boundScripts = new();
    Dictionary<string, ScriptInstance>? BoundScripts(ulong generation, ulong objectId, ulong lifetime)
        => m_boundScripts.TryGetValue((generation, objectId, lifetime), out Dictionary<string, ScriptInstance>? values) ? values : null;
    void RemoveBoundScript(ScriptInstance record)
    {
        GameObject owner = record.Binding.GameObject;
        var key = (record.Generation, owner.ObjectId, owner.SceneLifetime);
        if (!m_boundScripts.TryGetValue(key, out Dictionary<string, ScriptInstance>? values)) return;
        if (values.TryGetValue(record.Binding.SavedScriptId, out ScriptInstance? stored) && stored == record)
            values.Remove(record.Binding.SavedScriptId);
        if (values.Count == 0) m_boundScripts.Remove(key);
    }
    void AddBoundScript(ScriptInstance record)
    {
        GameObject owner = record.Binding.GameObject;
        if (owner.ObjectId == 0) return;
        var key = (record.Generation, owner.ObjectId, owner.SceneLifetime);
        if (!m_boundScripts.TryGetValue(key, out Dictionary<string, ScriptInstance>? values)) {
            values = new(StringComparer.Ordinal); m_boundScripts.Add(key, values);
        }
        values.Add(record.Binding.SavedScriptId, record);
    }
    ManagedRuntimeResult ValidateComponentRequirements(ScriptInstance record, ScriptExecutionScope? currentScope = null)
    {
        if (record.Type.RequiredComponentTypes.Count == 0) return new(BridgeStatus.OK);
        GameObject owner = record.Binding.GameObject;
        if (owner.ObjectId == 0 || owner.SceneLifetime == 0) return new(BridgeStatus.INVALID_ARGUMENT, "Required Component owner is unresolved.");
        ScriptExecutionScope scope = currentScope ?? new(m_bridge, this, record.Generation, record.Binding.InstanceId, record.OwnerId, 0, owner.SceneLifetime, ScriptCallback.ON_VALIDATE);
        foreach (Type type in record.Type.RequiredComponentTypes) {
            uint kind = NativeComponentFactory.GetKind(type);
            Dictionary<string, ScriptInstance>? attached = BoundScripts(record.Generation, owner.ObjectId, owner.SceneLifetime);
            bool present = kind != uint.MaxValue ? m_bridge.ReadComponent(scope, owner.ObjectId, kind)
                : attached is not null && attached.Values.Any(value => value.Binding.Active
                    && type.IsInstanceOfType(value.Instance) && m_bridge.HasScriptEntry(scope, owner.ObjectId, value.Binding.SavedScriptId));
            if (!present) return new(BridgeStatus.INVALID_ARGUMENT,
                $"CS_REQUIRED_COMPONENT {record.Type.TypeName}: owner '{owner.Guid}' requires {type.FullName}; attach it explicitly.");
        }
        return new(BridgeStatus.OK);
    }
}
