/// @file    ManagedScriptRuntime.DataAssets.cs
/// @brief   世代付き DataAsset schema と既存 TOML アセットの独立した値コピーを接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using Fbzz;
using System.Buffers;
using System.Text;
using System.Collections;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

public sealed partial class ManagedScriptRuntime : IScriptDataAssetRuntime
{
    DataAsset? IScriptDataAssetRuntime.LoadDataAsset(ScriptExecutionScope scope, Type requestedType, string reference)
    {
        if (!ScriptApiRuntime.IsSameScope(ScriptApiRuntime.Current, scope) || !m_generations.TryGetValue(scope.Generation, out ScriptGeneration? generation))
            throw new InvalidOperationException("DataAsset requires the current generation scope.");
        DataAssetTypeDescriptor descriptor = generation.Catalog.DataAssets.FirstOrDefault((DataAssetTypeDescriptor value) => value.Type == requestedType)
            ?? throw new InvalidOperationException("DataAsset type belongs to an unavailable code generation.");
        if (m_bridge is not IScriptDataAssetNativeBridge bridge) throw new NotSupportedException("DataAsset native services are unavailable.");
        using Stream? source = bridge.OpenDataAssetStream(scope, reference);
        if (source is null) return null;
        ScriptExecutionScope? previous = ScriptApiRuntime.Current;
        try
        {
            ScriptApiRuntime.Current = null;
            using JsonDocument document = JsonDocument.Parse(source, new JsonDocumentOptions { MaxDepth = StructuredFieldCodec.MAX_DEPTH + 4 });
            JsonElement root = document.RootElement;
            HashSet<string> keys = new(StringComparer.Ordinal);
            foreach (JsonProperty property in root.EnumerateObject())
                if (!keys.Add(property.Name)) throw new InvalidDataException("DataAsset has duplicate fields.");
            string declaredType = root.GetProperty("type").GetString()!;
            if (declaredType != descriptor.PersistentId && declaredType != descriptor.TypeName
                && !(requestedType.Name == declaredType && generation.Catalog.DataAssets.Count((DataAssetTypeDescriptor value) => value.Type.Name == declaredType) == 1))
                throw new InvalidDataException("DataAsset stored type does not match the requested type.");
            PortableDataAssetDocument.ValidateSchema(descriptor);
            if (root.TryGetProperty("formatVersion", out _)) return (DataAsset)PortableDataAssetDocument.Read(descriptor, root);
            // 参照時はスキーマで指定した既定値を使う。初期化子を評価するのは明示的な作成操作のときだけ。
            DataAsset result = (DataAsset)SettingsDocument.InertValue(descriptor);
            Dictionary<ScriptFieldDescriptor, object?> fields = new();
            foreach (ScriptFieldDescriptor field in descriptor.Fields.Where((ScriptFieldDescriptor field) => field.IsSetting))
            {
                JsonElement value;
                if ((root.TryGetProperty(field.Key, out _) ? 1 : 0) + field.PreviousKeys.Count((string key) => root.TryGetProperty(key, out _)) > 1)
                    throw new InvalidDataException($"DataAsset field has ambiguous migration keys: {field.Key}.");
                bool found = root.TryGetProperty(field.Key, out value);
                if (!found)
                    foreach (string key in field.PreviousKeys) if (root.TryGetProperty(key, out value)) { found = true; break; }
                if (!found) continue;
                object? decoded = field.Kind == ScriptFieldKind.STRUCTURED && value.ValueKind == JsonValueKind.Object && value.TryGetProperty("json", out JsonElement envelope)
                    ? StructuredFieldCodec.Decode(envelope.GetString()!, field.ValueType, static (string _) => throw new InvalidDataException("DataAsset cannot contain scene references."))
                    : ScriptFieldCodec.DecodeJson(value, field, static (string _) => throw new InvalidDataException("DataAsset cannot contain scene references."));
                if (!field.Validate(decoded) || (field.Kind == ScriptFieldKind.STRING && decoded is null)) throw new InvalidDataException($"Invalid DataAsset field: {field.Key}.");
                fields.Add(field, decoded);
            }
            foreach (ScriptFieldDescriptor field in descriptor.Fields.Where((ScriptFieldDescriptor field) => field.IsSetting))
            {
                object? value = fields.TryGetValue(field, out object? restored) ? restored : field.Read(result);
                if (!field.Validate(value) || (field.Kind == ScriptFieldKind.STRING && value is null))
                    throw new InvalidDataException($"Invalid DataAsset default: {field.Key}.");
            }
            foreach (KeyValuePair<ScriptFieldDescriptor, object?> field in fields) field.Key.AssignPrepared(result, field.Value);
            return result;
        }
        finally { ScriptApiRuntime.Current = previous; }
    }
}
