/// @file    ComponentReferenceCodec.cs
/// @brief   型付き参照の保存アドレスと runtime token の検証・値復元を共有する。
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text.Json;
using Fbzz;

namespace Fbzz.ManagedHost;

internal static class ComponentReferenceCodec
{
    internal static bool IsReference(Type type) => type.IsGenericType && type.GetGenericTypeDefinition() == typeof(ComponentRef<>);
    internal static Type TargetType(Type type) => type.GetGenericArguments()[0];
    internal static object Create(Type type, ComponentReferenceIdentity? identity)
    {
        if (!IsReference(type)) throw new InvalidDataException("Expected a ComponentRef<T> declared type.");
        if (identity is not null) Validate(identity, TargetType(type));
        ConstructorInfo constructor = type.GetConstructor(BindingFlags.Instance | BindingFlags.NonPublic, null, [typeof(ComponentReferenceIdentity)], null)!;
        return constructor.Invoke([identity]);
    }
    internal static void Validate(ComponentReferenceIdentity identity, Type targetType)
    {
        ScriptFieldCodec.ValidateGuid(identity.OwnerGuid);
        if (identity.Kind == "native") {
            Type facade = NativeComponentFactory.GetType(identity.ComponentKind) ?? throw new InvalidDataException("Unknown native Component reference kind.");
            if (!targetType.IsAssignableFrom(facade) || identity.SavedScriptId.Length != 0 || identity.TypeKey.Length != 0)
                throw new InvalidDataException("Native Component reference does not match its declared type.");
        } else if (identity.Kind == "script") {
            if (!typeof(Script).IsAssignableFrom(targetType) && targetType != typeof(Component)
                || identity.ComponentKind != uint.MaxValue || !Guid.TryParseExact(identity.SavedScriptId, "D", out Guid id) || id == Guid.Empty
                || string.IsNullOrWhiteSpace(identity.TypeKey) || identity.TypeKey.Contains('\0'))
                throw new InvalidDataException("Script reference requires a saved Script UUID and persistent type key.");
        } else throw new InvalidDataException("Unknown Component reference kind.");
        if ((identity.ObjectId == 0) != (identity.SceneLifetime == 0)) throw new InvalidDataException("Reference object and Scene runtime tokens must be both present or absent.");
        if (identity.Kind == "script" && identity.ObjectId != 0 && (!Guid.TryParseExact(identity.ScriptBirth, "D", out Guid birth) || birth == Guid.Empty))
            throw new InvalidDataException("Resolved Script reference requires an exact adapter birth token.");
    }
    internal static Dictionary<string, object?> Address(ComponentReferenceIdentity identity) => new() {
        ["kind"] = identity.Kind, ["ownerGuid"] = identity.OwnerGuid,
        ["componentKind"] = identity.ComponentKind, ["savedScriptId"] = identity.SavedScriptId, ["typeKey"] = identity.TypeKey
    };
    internal static ComponentReferenceIdentity ReadAddress(JsonElement json, Type type)
    {
        if (json.ValueKind != JsonValueKind.Object || json.EnumerateObject().Count() != 1 || !json.TryGetProperty("$component", out JsonElement address)
            || address.ValueKind != JsonValueKind.Object || address.EnumerateObject().Count() != 5)
            throw new InvalidDataException("Component reference requires a typed $component address.");
        ComponentReferenceIdentity identity = new(address.GetProperty("kind").GetString() ?? "", address.GetProperty("ownerGuid").GetString() ?? "",
            address.GetProperty("componentKind").GetUInt32(), address.GetProperty("savedScriptId").GetString() ?? "", address.GetProperty("typeKey").GetString() ?? "");
        Validate(identity, TargetType(type));
        return identity;
    }
    internal static bool SameAddress(ComponentReferenceIdentity left, ComponentReferenceIdentity right)
        => left.Kind == right.Kind && left.OwnerGuid == right.OwnerGuid && left.ComponentKind == right.ComponentKind
            && left.SavedScriptId == right.SavedScriptId && left.TypeKey == right.TypeKey;
    internal static Dictionary<string, ComponentReferenceIdentity> Paths(object? value, Type type)
    {
        Dictionary<string, ComponentReferenceIdentity> values = new(StringComparer.Ordinal);
        void Visit(object? current, Type declared, string path, HashSet<object> ancestors) {
            if (current is null) return;
            if (IsReference(declared)) {
                if (((IComponentReference)current).Identity is ComponentReferenceIdentity identity) values.Add(path, identity);
                return;
            }
            if (ManagedFieldSchema.Kind(declared) is not ("object" or "list")) return;
            if (!declared.IsValueType && !ancestors.Add(current)) throw new InvalidDataException("Reference settings must not contain cycles.");
            try {
                if (ManagedFieldSchema.Element(declared) is Type element) {
                    int index = 0;
                    foreach (object? item in (System.Collections.IEnumerable)current)
                        Visit(item, element, StructuredFieldCodec.ChildPath(path, (index++).ToString(CultureInfo.InvariantCulture)), ancestors);
                } else foreach (ManagedFieldSchema.Member member in ManagedFieldSchema.Fields(declared))
                    Visit(member.Field.GetValue(current), member.Field.FieldType, StructuredFieldCodec.ChildPath(path, member.Key), ancestors);
            } finally { if (!declared.IsValueType) ancestors.Remove(current); }
        }
        Visit(value, type, "", new(ReferenceEqualityComparer.Instance));
        return values;
    }
}
