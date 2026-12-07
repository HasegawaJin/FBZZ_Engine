/// @file    ManagedScriptRuntime.ComponentReferences.cs
/// @brief   ManagedScriptRuntime が型付き参照を解決する IComponentReferenceLookup 実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using Fbzz;
using System.Buffers;
using System.Text;
using System.Text.Json;
using System.Collections;
using System.Globalization;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

public sealed partial class ManagedScriptRuntime : IComponentReferenceLookup
{
    internal bool IsComponentAlivePrepared(ScriptInstance record, ComponentReferenceIdentity identity)
    {
        if (identity.ObjectId == 0 || identity.SceneLifetime != record.Binding.GameObject.SceneLifetime) return false;
        ScriptExecutionScope scope = new(m_bridge, this, record.Generation, record.Binding.InstanceId, record.OwnerId, 0, identity.SceneLifetime, ScriptCallback.ON_VALIDATE);
        if (!m_bridge.IsAlive(scope, identity.ObjectId)) return false;
        if (identity.Kind == "native") return identity.ComponentLifetime != 0
            && m_bridge.ReadComponentLifetime(scope, identity.ObjectId, identity.ComponentKind) == identity.ComponentLifetime;
        return identity.Generation == record.Generation && TryInstance(identity.Generation, identity.ScriptInstanceId, out ScriptInstance? target)
            && target.Binding.Active && target.Binding.ScriptBirth == identity.ScriptBirth && target.Type.PersistentId == identity.TypeKey
            && target.Binding.SavedScriptId == identity.SavedScriptId && target.Binding.GameObject.ObjectId == identity.ObjectId
            && target.Binding.GameObject.SceneLifetime == identity.SceneLifetime && m_bridge.HasScriptEntry(scope, identity.ObjectId, identity.SavedScriptId);
    }
    Component? IComponentReferenceLookup.GetHeldReference(ScriptExecutionScope scope, ComponentReferenceIdentity identity, Type declaredType)
    {
        if (!ScriptApiRuntime.IsSameScope(scope, ScriptApiRuntime.Current) || identity.Generation != scope.Generation
            || !TryInstance(scope.Generation, identity.ScriptInstanceId, out ScriptInstance? record) || !record.Binding.Active
            || record.Binding.SavedScriptId != identity.SavedScriptId || record.Type.PersistentId != identity.TypeKey
            || record.Binding.ScriptBirth != identity.ScriptBirth
            || record.Binding.GameObject.ObjectId != identity.ObjectId || record.Binding.GameObject.SceneLifetime != identity.SceneLifetime
            || record.Binding.GameObject.Guid != identity.OwnerGuid || !declaredType.IsInstanceOfType(record.Instance)
            || !m_bridge.HasScriptEntry(scope, identity.ObjectId, identity.SavedScriptId)) return null;
        return record.Instance;
    }
    internal ComponentReferenceIdentity ResolveComponentReferencePrepared(ScriptInstance record, ComponentReferenceIdentity address, Type wrapperType)
    {
        ComponentReferenceCodec.Validate(address, ComponentReferenceCodec.TargetType(wrapperType));
        ScriptExecutionScope scope = new(m_bridge, this, record.Generation, record.Binding.InstanceId, record.OwnerId, 0,
            record.Binding.GameObject.SceneLifetime, ScriptCallback.ON_VALIDATE);
        ComponentReferenceIdentity resolved = m_bridge.ResolveComponentReference(scope, address);
        if (resolved.Kind == "script" && resolved.ObjectId != 0) {
            ScriptInstance? target = BoundScripts(record.Generation, resolved.ObjectId, resolved.SceneLifetime)?.GetValueOrDefault(address.SavedScriptId);
            if (target is null) return address with { ObjectId = 0, SceneLifetime = 0, ComponentLifetime = 0, ScriptInstanceId = 0, Generation = 0 };
            if (target.Type.PersistentId != address.TypeKey || !ComponentReferenceCodec.TargetType(wrapperType).IsInstanceOfType(target.Instance))
                throw new InvalidDataException("Saved Script reference is incompatible with the declared target type.");
            if (target.Binding.ScriptBirth != resolved.ScriptBirth) throw new InvalidDataException("Saved Script reference belongs to a different adapter lifetime.");
            resolved = resolved with { ScriptInstanceId = target.Binding.InstanceId, Generation = record.Generation };
        }
        return resolved;
    }
    internal object? RebindReloadReferences(ScriptInstance record, object? value, Type declared)
    {
        if (value is null) return null;
        if (ComponentReferenceCodec.IsReference(declared)) {
            ComponentReferenceIdentity? identity = ((IComponentReference)value).Identity;
            if (identity is null || identity.Kind != "script" || identity.ObjectId == 0) return value;
            if (!TryInstance(identity.Generation, identity.ScriptInstanceId, out ScriptInstance? previous) || !previous.Binding.Active
                || previous.Binding.SavedScriptId != identity.SavedScriptId || previous.Binding.GameObject.ObjectId != identity.ObjectId
                || previous.Binding.ScriptBirth != identity.ScriptBirth
                || previous.Binding.GameObject.SceneLifetime != identity.SceneLifetime) return value;
            ScriptInstance? next = BoundScripts(record.Generation, identity.ObjectId, identity.SceneLifetime)?.GetValueOrDefault(identity.SavedScriptId);
            if (next is null || next.Binding.ScriptBirth != identity.ScriptBirth || next.Type.PersistentId != identity.TypeKey
                || !ComponentReferenceCodec.TargetType(declared).IsInstanceOfType(next.Instance)) return value;
            return ComponentReferenceCodec.Create(declared, identity with { ScriptInstanceId = next.Binding.InstanceId, Generation = record.Generation });
        }
        if (ManagedFieldSchema.Element(declared) is Type element && value is System.Collections.IList values) {
            for (int index = 0; index < values.Count; index++) values[index] = RebindReloadReferences(record, values[index], element);
        } else if (ManagedFieldSchema.Kind(declared) == "object")
            foreach (ManagedFieldSchema.Member field in ManagedFieldSchema.Fields(declared)) field.Field.SetValue(value, RebindReloadReferences(record, field.Field.GetValue(value), field.Field.FieldType));
        return value;
    }
    public ManagedRuntimeResult ResolveSavedComponentReferences(ulong generation, ulong instanceId)
    {
        if (!IsPreparationThread()) return new(BridgeStatus.INVALID_SCOPE);
        if (!TryInstance(generation, instanceId, out ScriptInstance? record)) return new(BridgeStatus.STALE_GENERATION);
        try {
            object? Visit(object? value, Type type) {
                if (value is null) return null;
                if (ComponentReferenceCodec.IsReference(type)) {
                    ComponentReferenceIdentity? identity = ((IComponentReference)value).Identity;
                    return identity is null || identity.ObjectId != 0 ? value : ComponentReferenceCodec.Create(type, ResolveComponentReferencePrepared(record, identity, type));
                }
                if (ManagedFieldSchema.Element(type) is Type element && value is System.Collections.IList list)
                    for (int index = 0; index < list.Count; index++) list[index] = Visit(list[index], element);
                else if (ManagedFieldSchema.Kind(type) == "object")
                    foreach (ManagedFieldSchema.Member field in ManagedFieldSchema.Fields(type)) field.Field.SetValue(value, Visit(field.Field.GetValue(value), field.Field.FieldType));
                return value;
            }
            Dictionary<ScriptFieldDescriptor, object?> prepared = SettingsDocument.Capture(record.Type, record.Instance);
            foreach (ScriptFieldDescriptor field in prepared.Keys.ToArray()) prepared[field] = Visit(prepared[field], field.ValueType);
            SettingsDocument.Validate(prepared, record.Type.TypeName);
            foreach ((ScriptFieldDescriptor field, object? value) in prepared) field.AssignPrepared(record.Instance, value);
            return new(BridgeStatus.OK);
        } catch (Exception exception) { return new(BridgeStatus.INVALID_ARGUMENT, Describe(exception)); }
    }
}
