/// @file    ManagedScriptRuntime.SettingsValidation.cs
/// @brief   Script settings delta validation shared by VALIDATE_FIELDS and PREPARE_SETTINGS.
/// @author  Hasegawa Jin
/// @date    2026-12-07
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

public sealed partial class ManagedScriptRuntime
{
    /// @brief 呼び出し側が明示した参照の扱い (再接続・移動・厳密な取り込み)。
    internal sealed class SettingsReferenceIntents
    {
        internal readonly Dictionary<string, SettingsReferenceSnapshot.Identity> Exact = new(StringComparer.Ordinal); ///< path ごとの厳密な参照 token。
        internal readonly HashSet<string> Rebind = new(StringComparer.Ordinal); ///< 現在の Scene で解決し直す leaf path。
        internal readonly Dictionary<string, string> Moves = new(StringComparer.Ordinal); ///< 移動先 path から移動元 path への対応。
    }

    /// @brief transaction 要求の exactReferences / rebind / moves を読む。
    /// @param[in] request target 1 件分の要求。
    /// @return 参照の明示指定。
    internal static SettingsReferenceIntents ReadReferenceIntents(JsonElement request)
    {
        SettingsReferenceIntents intents = new();
        if (request.TryGetProperty("exactReferences", out JsonElement exact)) {
            if (exact.ValueKind != JsonValueKind.Object) throw new InvalidDataException("Exact imported references require an object.");
            foreach (JsonProperty property in exact.EnumerateObject())
                if (!intents.Exact.TryAdd(property.Name, ReadReferenceIdentity(property.Value))) throw new InvalidDataException("Duplicate imported reference path.");
        }
        if (request.TryGetProperty("rebind", out JsonElement paths)) {
            if (paths.ValueKind != JsonValueKind.Array) throw new InvalidDataException("Reference rebind paths require an array.");
            foreach (JsonElement path in paths.EnumerateArray()) if (!intents.Rebind.Add(ReferencePath(path.GetString() ?? ""))) throw new InvalidDataException("Duplicate rebind path.");
        }
        if (request.TryGetProperty("moves", out JsonElement entries)) {
            if (entries.ValueKind != JsonValueKind.Array) throw new InvalidDataException("Reference moves require an array.");
            foreach (JsonElement entry in entries.EnumerateArray()) {
                Keys(entry, "fromPath", "toPath");
                string from = ReferencePath(entry.GetProperty("fromPath").GetString() ?? ""), to = ReferencePath(entry.GetProperty("toPath").GetString() ?? "");
                if (intents.Rebind.Contains(to) || !intents.Moves.TryAdd(to, from)) throw new InvalidDataException("Reference moves require existing source paths and unique, non-rebound destination paths.");
            }
        }
        return intents;
    }

    /// @brief 再接続する leaf path だけを指定した参照の明示指定を作る。
    /// @param[in] paths 再接続する leaf path。
    /// @return 参照の明示指定。
    internal static SettingsReferenceIntents RebindOnlyIntents(IEnumerable<string> paths)
    {
        SettingsReferenceIntents intents = new();
        foreach (string path in paths) if (!intents.Rebind.Add(ReferencePath(path))) throw new InvalidDataException("Duplicate rebind path.");
        return intents;
    }

    /// @brief 参照 path が RFC 6901 の leaf path として正しいかを確かめる。
    /// @param[in] path 検査する path。
    /// @return 入力と同じ path。
    /// @see https://www.rfc-editor.org/rfc/rfc6901 RFC 6901 JSON Pointer, Section 3 Syntax / Section 4 Evaluation.
    static string ReferencePath(string path)
    {
        if (!path.StartsWith("/", StringComparison.Ordinal) || path.Length > SettingsProtocolLimits.MAX_PATH_CHARACTERS) throw new InvalidDataException("Reference paths must be RFC 6901 leaf paths.");
        for (int index = 0; index < path.Length; index++) if (path[index] == '~' && (++index >= path.Length || path[index] is not ('0' or '1')))
            throw new InvalidDataException("Invalid RFC 6901 escape.");
        return path;
    }

    /// @brief 設定の差分を候補へ適用する。VALIDATE_FIELDS と PREPARE_SETTINGS が共有する唯一の入口。
    /// @param[in] record 対象の Script 個体。
    /// @param[in,out] candidate 差分を書き込む、生個体と独立した候補。
    /// @param[in] fields 設定 field の差分 (JSON object)。
    /// @param[in] intents 参照の明示指定。
    /// @param[in] retainReferences true なら現在の参照 token を path / GUID で引き継ぎ、曖昧な配置変更を拒否する。false なら全参照を現在の Scene で解決する。
    /// @param[in] request patches を含む target 要求。fields だけの検証では default。
    /// @return patches が構造 (配列の件数・並び) を変えた path。
    /// @note 値の範囲・必須参照の検査は含まない。呼び出し側が SettingsDocument.Validate で行う。
    /// @note 曖昧な保持 GUID の配置変更は fields の全置換だけを検査する。patches は変更する要素だけを指すため path と GUID で解決する。
    internal HashSet<string> ApplySettingsDelta(ScriptInstance record, Script candidate, JsonElement fields, SettingsReferenceIntents intents,
        bool retainReferences, JsonElement request = default)
    {
        if (fields.ValueKind != JsonValueKind.Object) throw new InvalidDataException("Settings delta must be an object.");
        Dictionary<string, GameObject> retained = new(StringComparer.Ordinal);
        Dictionary<string, ComponentReferenceIdentity> retainedComponents = new(StringComparer.Ordinal);
        if (retainReferences) {
            foreach (ScriptFieldDescriptor field in record.Type.Fields.Where(field => field.IsSetting))
                foreach ((string path, ComponentReferenceIdentity reference) in ComponentReferenceCodec.Paths(field.Read(record.Instance), field.ValueType))
                    retainedComponents.Add(StructuredFieldCodec.ChildPath("", field.Key) + path, reference);
            foreach (ScriptFieldDescriptor field in record.Type.Fields.Where(field => field.IsSetting))
                foreach ((string path, GameObject reference) in StructuredFieldCodec.ReferencePaths(field.Read(record.Instance), field.ValueType))
                    retained.Add(StructuredFieldCodec.ChildPath("", field.Key) + path, reference);
        }
        Dictionary<string, GameObject[]> byGuid = retained.Values.GroupBy(static reference => reference.Guid, StringComparer.Ordinal)
            .ToDictionary(static group => group.Key, static group => group.ToArray(), StringComparer.Ordinal);
        Dictionary<string, SettingsReferenceSnapshot.Identity> imported = intents.Exact;
        HashSet<string> rebind = intents.Rebind;
        Dictionary<string, string> moves = intents.Moves;
        HashSet<string> importedUsed = new(StringComparer.Ordinal), used = new(StringComparer.Ordinal);
        foreach (string from in moves.Values)
            if (!retained.ContainsKey(from) && !retainedComponents.ContainsKey(from)) throw new InvalidDataException("Reference moves require existing source paths and unique, non-rebound destination paths.");
        HashSet<string> structural = new(StringComparer.Ordinal);
        List<string> writtenPaths = new();
        Dictionary<string, HashSet<string>>? incoming = null;
        void Unique(string path) {
            if (writtenPaths.Any(previous => path == previous || path.StartsWith(previous + "/", StringComparison.Ordinal) || previous.StartsWith(path + "/", StringComparison.Ordinal)))
                throw new InvalidDataException($"Duplicate or overlapping setting patch: {path}.");
            writtenPaths.Add(path);
        }
        GameObject Resolve(string fullPath, string guid) {
            used.Add(fullPath);
            if (incoming is not null) {
                if (!incoming.TryGetValue(guid, out HashSet<string>? incomingPaths)) incoming.Add(guid, incomingPaths = new(StringComparer.Ordinal));
                incomingPaths.Add(fullPath);
            }
            if (imported.TryGetValue(fullPath, out SettingsReferenceSnapshot.Identity? token)) {
                GameObject exact = new(Number(token.objectId), Number(token.sceneLifetime), token.guid);
                if (token.kind is not null || guid != token.guid || !IsExactImportedGameObject(record, exact)) throw new InvalidDataException("Imported GameObject token no longer matches its live saved address.");
                importedUsed.Add(fullPath); return exact;
            }
            if (rebind.Contains(fullPath)) return ResolveGameObject(record, guid);
            if (moves.TryGetValue(fullPath, out string? source)) {
                if (!retained.TryGetValue(source, out GameObject? moved)) throw new InvalidDataException("Reference move target kind differs from its source.");
                if (moved.Guid != guid) throw new InvalidDataException($"Reference move GUID mismatch at {fullPath}.");
                return moved;
            }
            if (retained.TryGetValue(fullPath, out GameObject? previous) && previous.Guid == guid) return previous;
            if (byGuid.TryGetValue(guid, out GameObject[]? matching)) {
                GameObject first = matching[0];
                if (matching.Any(reference => reference.ObjectId != first.ObjectId || reference.SceneLifetime != first.SceneLifetime))
                    throw new InvalidDataException($"Ambiguous reference identity at {fullPath}; supply an explicit move or rebind.");
                return first;
            }
            return ResolveGameObject(record, guid);
        }
        ComponentReferenceIdentity ResolveComponent(string path, ComponentReferenceIdentity address, Type wrapper) {
            used.Add(path);
            if (imported.ContainsKey(path)) { importedUsed.Add(path); return ResolveExactImportedComponent(record, path, address, wrapper, imported); }
            if (rebind.Contains(path)) return ResolveComponentReferencePrepared(record, address, wrapper);
            if (moves.TryGetValue(path, out string? source)) {
                if (!retainedComponents.TryGetValue(source, out ComponentReferenceIdentity? moved) || !ComponentReferenceCodec.SameAddress(address, moved))
                    throw new InvalidDataException($"Component reference move address mismatch at {path}.");
                return moved;
            }
            if (retainedComponents.TryGetValue(path, out ComponentReferenceIdentity? previous) && ComponentReferenceCodec.SameAddress(address, previous)) return previous;
            ComponentReferenceIdentity[] matching = retainedComponents.Values.Where(value => ComponentReferenceCodec.SameAddress(value, address)).Distinct().ToArray();
            if (matching.Length > 1) throw new InvalidDataException($"Ambiguous Component lifetime at {path}; supply an explicit move or rebind.");
            return matching.Length == 1 ? matching[0] : ResolveComponentReferencePrepared(record, address, wrapper);
        }
        // 同じ GUID で token が異なる保持参照の path 集合が変わるとき、新しい path はすべて明示指定を要する。
        void RejectAmbiguousLayout(string rootPath, Dictionary<string, HashSet<string>> next) {
            foreach (IGrouping<string, KeyValuePair<string, GameObject>> group in retained
                .Where(pair => pair.Key == rootPath || pair.Key.StartsWith(rootPath + "/", StringComparison.Ordinal))
                .GroupBy(static pair => pair.Value.Guid, StringComparer.Ordinal)) {
                GameObject token = group.First().Value;
                if (!group.Any(pair => pair.Value.ObjectId != token.ObjectId || pair.Value.SceneLifetime != token.SceneLifetime)
                    || !next.TryGetValue(group.Key, out HashSet<string>? nextPaths)) continue;
                HashSet<string> oldPaths = group.Select(static pair => pair.Key).ToHashSet(StringComparer.Ordinal);
                if (!oldPaths.SetEquals(nextPaths) && nextPaths.Any(path => !rebind.Contains(path) && !moves.ContainsKey(path) && !imported.ContainsKey(path)))
                    throw new InvalidDataException($"Ambiguous retained GUID layout in {rootPath}; explicitly select each retained reference with rebind or moves.");
            }
        }
        foreach (JsonProperty property in fields.EnumerateObject()) {
            ScriptFieldDescriptor? field = record.Type.Fields.FirstOrDefault(field => field.IsSetting && (field.Key == property.Name || field.PreviousKeys.Contains(property.Name)));
            if (field is null) throw new InvalidDataException($"Unknown setting: {property.Name}.");
            string rootPath = StructuredFieldCodec.ChildPath("", field.Key);
            Unique(rootPath);
            incoming = new(StringComparer.Ordinal);
            field.AssignPrepared(candidate, StructuredFieldCodec.DecodeValue(property.Value, field.ValueType, guid => ResolveGameObject(record, guid),
                (path, guid) => Resolve(rootPath + path, guid), validate: false,
                resolveComponent: (path, address, wrapper) => ResolveComponent(rootPath + path, address, wrapper)));
            if (retainReferences) RejectAmbiguousLayout(rootPath, incoming);
            incoming = null;
        }
        if (request.ValueKind == JsonValueKind.Object && request.TryGetProperty("patches", out JsonElement patches)) {
            if (patches.ValueKind != JsonValueKind.Array) throw new InvalidDataException("Settings patches require an array.");
            SettingsPatchValue.ApplyBatch(record.Type, candidate, patches, (value, type, path) => StructuredFieldCodec.DecodeValue(value, type,
                guid => ResolveGameObject(record, guid), (child, guid) => Resolve(path + child, guid), validate: false,
                resolveComponent: (child, address, wrapper) => ResolveComponent(path + child, address, wrapper)), Unique, structural);
        }
        if (!rebind.IsSubsetOf(used) || moves.Keys.Any(path => !used.Contains(path)) || importedUsed.Count != imported.Count) throw new InvalidDataException("Reference rebind/move/import destinations must identify nonempty leaves in the delta.");
        return structural;
    }

    /// @brief 全設定値の検査 (範囲・型・null) と、必要なら実行開始に要る必須参照の生存を検査する。
    /// @param[in] record 対象の Script 個体。
    /// @param[in] values 検査する全設定値。
    /// @param[in] requireLive true なら必須参照が生きていることを要求する。
    /// @return 失敗したときだけ診断を返す。
    internal ManagedRuntimeResult? CheckSettingValues(ScriptInstance record, Dictionary<ScriptFieldDescriptor, object?> values, bool requireLive)
    {
        SettingsDocument.Validate(values, record.Type.TypeName);
        if (!requireLive) return null;
        foreach ((ScriptFieldDescriptor field, object? value) in values)
            if (!field.ValidateRequired(value, (GameObject reference) => IsAlivePrepared(record, reference), identity => IsComponentAlivePrepared(record, identity), out string path))
                return new(BridgeStatus.INVALID_ARGUMENT, $"CS_REQUIRED_REFERENCE {record.Type.TypeName}.{field.Key}{path}: a required reference must be live; required collections must be nonempty with every element live.");
        return null;
    }
}
