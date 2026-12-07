/// @file    ManagedScriptRuntime.SettingsTransactions.cs
/// @brief   Detached setting candidates and atomic normalized snapshot publication.
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Fbzz;
using System.Buffers;
using System.Collections;
using System.Reflection;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

public sealed partial class ManagedScriptRuntime
{
    const int MAX_SETTINGS_TRANSACTIONS = 256;
    readonly Dictionary<ulong, SettingsTransaction> m_settingsTransactions = new();
    ulong m_nextSettingsTransaction = 1;
    long m_settingsTransactionBytes;
    internal long SettingsTransactionBytes => m_settingsTransactionBytes;
    internal long SettingsTransactionStorageBytes => m_settingsTransactions.Values.Sum(transaction => transaction.Preview.StorageBytes
        + (transaction.CompactPreview?.StorageBytes ?? 0) + transaction.Targets.Sum(target => target.Changes.Sum(change => change.StorageBytes)));
    internal string CurrentSettingsHash(ScriptInstance record) => SettingsDocument.Hash(record.Type.Fields.Where(field => field.IsSetting).ToDictionary(field => field, field => field.Read(record.Instance)));
    internal int SettingsTransactionCount => m_settingsTransactions.Count;

    sealed class SettingsTarget
    {
        internal ScriptInstance? Record;
        internal required ScriptTypeDescriptor Type;
        internal required ulong OwnerId;
        internal required bool Initial;
        internal required ulong Id;
        internal required ulong Counter;
        internal required ulong SceneLifetime;
        internal required ulong ObjectId;
        internal required string OwnerGuid;
        internal required string SavedScriptId;
        internal required Dictionary<ScriptFieldDescriptor, object?> Before;
        internal required Dictionary<ScriptFieldDescriptor, object?> After;
        internal required string BeforeRevision;
        internal required string AfterRevision;
        internal required SettingsLeafChanges.Change[] Changes;
    }
    sealed class SettingsTransaction
    {
        internal required ulong Generation;
        internal required SettingsTarget[] Targets;
        internal required ImmutableValueSnapshot Preview;
        internal required long Bytes;
        internal ImmutableValueSnapshot? CompactPreview;
        internal required long CompactBytes;
        internal bool Applied;
        internal bool EverApplied;
    }

    /// @note Existing edits clone settings without constructors. Reset runs only for a newly added instance; Engine scope is absent during candidate callbacks.
    public ManagedRuntimeResult PrepareSettings(ulong generation, string json, out ulong token)
    {
        token = 0;
        try { using JsonDocument document = JsonDocument.Parse(json); return PrepareSettingsDocument(generation, document.RootElement, out token); }
        catch (Exception exception) { return new(BridgeStatus.INVALID_ARGUMENT, Describe(exception)); }
    }
    internal ManagedRuntimeResult PrepareSettingsDocument(ulong generation, JsonElement root, out ulong token)
    {
        token = 0;
        if (!IsPreparationThread()) return new(BridgeStatus.INVALID_SCOPE);
        if (m_settingsTransactions.Count >= MAX_SETTINGS_TRANSACTIONS) return new(BridgeStatus.PENDING_LIMIT, "Discard old setting previews or Undo receipts before preparing more.");
        List<SettingsTarget> targets = new();
        ImmutableValueSnapshot? pendingPreview = null, pendingCompact = null;
        try {
            Keys(root, "targets");
            JsonElement requests = root.GetProperty("targets");
            if (requests.ValueKind != JsonValueKind.Array || requests.GetArrayLength() == 0) throw new InvalidDataException("A settings transaction requires a nonempty batch of exact targets.");
            HashSet<ulong> ids = new();
            long bytes = 0;
            foreach (JsonElement request in requests.EnumerateArray()) {
                Keys(request, "instanceId", "expectedRevision", "editSession", "fields", "patches", "rebind", "moves", "initial", "action", "exactReferences");
                ulong id = Id(request.GetProperty("instanceId"));
                if (!ids.Add(id)) throw new InvalidDataException("Duplicate transaction target.");
                if (!TryInstance(generation, id, out ScriptInstance? record)) return new(BridgeStatus.STALE_GENERATION);
                if (request.TryGetProperty("editSession", out JsonElement editSession)) {
                    if (!TryEdit(generation, Id(editSession), out SettingsEditSession? selectedEdit) || selectedEdit.Id != id ||
                        selectedEdit.Failed || selectedEdit.Prepared != 0 || request.GetProperty("expectedRevision").GetString() != selectedEdit.Revision)
                        throw new InvalidDataException("The batch edit session must match its exact document and starting revision.");
                }
                Dictionary<ScriptFieldDescriptor, object?> before = CaptureSettings(record);
                string beforeRevision = SettingsHash(before);
                if (request.GetProperty("expectedRevision").GetString() != beforeRevision) return new(BridgeStatus.INVALID_ARGUMENT, "SETTINGS_CONFLICT: refresh the current settings snapshot.");
                Script candidate = (Script)RuntimeHelpers.GetUninitializedObject(record.Type.Type);
                AssignSettings(candidate, CopySettings(before));
                bool initial = request.TryGetProperty("initial", out JsonElement initialFlag) && initialFlag.GetBoolean();
                if (initial) InvokeCandidate(record, candidate, ScriptCallback.RESET);
                JsonElement fields = request.TryGetProperty("fields", out JsonElement explicitFields) ? explicitFields : JsonSerializer.SerializeToElement(new Dictionary<string, object?>());
                HashSet<string> structural = ApplySettingsDelta(record, candidate, fields, ReadReferenceIntents(request), retainReferences: true, request);
                if (request.TryGetProperty("action", out JsonElement action)) {
                    if (initial) throw new InvalidDataException("Editor actions require an existing Script; add and configure it before invoking an action.");
                    ManagedEditorActions.Invoke(record.Type, candidate, action.GetString() ?? "");
                }
                InvokeCandidate(record, candidate, ScriptCallback.ON_VALIDATE);
                Dictionary<ScriptFieldDescriptor, object?> after = CaptureSettings(record, candidate);
                if (CheckSettingValues(record, after, requireLive: false) is ManagedRuntimeResult invalid) return invalid;
                SettingsLeafChanges.Change[] changes = SettingsLeafChanges.Diff(before, after, initial, structural);
                string afterRevision = SettingsHash(after);
                targets.Add(new SettingsTarget {
                    Record = record, Type = record.Type, OwnerId = record.OwnerId, Initial = initial, Id = id, Counter = record.SettingsRevision, SceneLifetime = record.Binding.GameObject.SceneLifetime,
                    ObjectId = record.Binding.GameObject.ObjectId, OwnerGuid = record.Binding.GameObject.Guid, SavedScriptId = record.Binding.SavedScriptId, Before = before, After = after,
                    BeforeRevision = beforeRevision, AfterRevision = afterRevision, Changes = changes
                });
            }
            string compactPreview = JsonSerializer.Serialize(new {
                compact = true, targets = targets.Select(target => new {
                    instanceId = target.Id.ToString(CultureInfo.InvariantCulture),
                    ownerGuid = target.OwnerGuid, savedScriptId = target.SavedScriptId, sourceInstanceId = target.Id.ToString(CultureInfo.InvariantCulture),
                    beforeRevision = target.BeforeRevision, afterRevision = target.AfterRevision,
                    changedPathCount = target.Changes.Length, action = target.Initial ? "add" : "update"
                }).ToArray()
            });
            long compactBytes = Encoding.UTF8.GetByteCount(compactPreview);
            foreach (SettingsTarget target in targets)
                foreach (SettingsLeafChanges.Change change in target.Changes)
                    compactBytes = checked(compactBytes + change.ResidentBytes + Encoding.UTF8.GetByteCount(change.Path));
            pendingPreview = ImmutableValueSnapshot.Capture(compactPreview, typeof(string));
            bytes = checked(pendingPreview.ResidentBytes + compactBytes);
            foreach (SettingsTarget target in targets) { target.Before.Clear(); target.After.Clear(); }
            token = m_nextSettingsTransaction++;
            m_settingsTransactions.Add(token, new SettingsTransaction { Generation = generation, Targets = targets.ToArray(), Preview = pendingPreview, Bytes = bytes, CompactPreview = pendingCompact, CompactBytes = compactBytes });
            m_settingsTransactionBytes += bytes;
            return new(BridgeStatus.OK);
        } catch (Exception exception) { token = 0; return new(BridgeStatus.INVALID_ARGUMENT, Describe(exception)); }
        finally {
            if (token == 0) {
                pendingPreview?.Dispose(); pendingCompact?.Dispose();
                foreach (SettingsTarget target in targets) foreach (SettingsLeafChanges.Change change in target.Changes) change.Dispose();
            }
        }
    }

    public ManagedRuntimeResult ReadPreparedSettings(ulong generation, ulong token, out string preview)
    {
        preview = "";
        if (!IsPreparationThread()) return new(BridgeStatus.INVALID_SCOPE);
        if (!m_settingsTransactions.TryGetValue(token, out SettingsTransaction? transaction) || transaction.Generation != generation) return new(BridgeStatus.STALE_GENERATION);
        preview = (string)transaction.Preview.RestoreValue(typeof(string))!;
        return new(BridgeStatus.OK);
    }

    /// @note Commit/Undo/Redo never rerun callbacks. All targets are compared and cloned before the first live assignment.
    public ManagedRuntimeResult PublishSettings(ulong generation, ulong token, bool restore, string remapJson = "")
    {
        if (!IsPreparationThread()) return new(BridgeStatus.INVALID_SCOPE);
        if (!m_settingsTransactions.TryGetValue(token, out SettingsTransaction? transaction) || transaction.Generation != generation) return new(BridgeStatus.STALE_GENERATION);
        if (restore && !transaction.EverApplied) return new(BridgeStatus.INVALID_ARGUMENT, "The settings transaction was never committed.");
        if (transaction.Applied == !restore && transaction.EverApplied) return new(BridgeStatus.OK);
        try {
            Dictionary<ulong, (ulong Id, string Revision)> replacements = new();
            if (remapJson.Length != 0) {
                using JsonDocument remap = JsonDocument.Parse(remapJson);
                Keys(remap.RootElement, "replacements");
                foreach (JsonElement entry in remap.RootElement.GetProperty("replacements").EnumerateArray()) {
                    Keys(entry, "previousId", "instanceId", "expectedRevision");
                    if (restore || !replacements.TryAdd(Id(entry.GetProperty("previousId")), (Id(entry.GetProperty("instanceId")), entry.GetProperty("expectedRevision").GetString() ?? "")))
                        throw new InvalidDataException("Invalid or duplicate re-add replacement.");
                }
            }
            List<(SettingsTarget Target, ScriptInstance Record, ulong Id, Dictionary<ScriptFieldDescriptor, object?> Values, Dictionary<ScriptFieldDescriptor, object?> Rollback)> prepared = new();
            HashSet<ulong> destinationIds = new();
            foreach (SettingsTarget target in transaction.Targets) {
                bool replaced = replacements.TryGetValue(target.Id, out var replacement);
                ulong currentId = replaced ? replacement.Id : target.Id;
                if (!destinationIds.Add(currentId)) return new(BridgeStatus.INVALID_ARGUMENT, "Duplicate settings publication target identity.");
                if (!TryInstance(generation, currentId, out ScriptInstance? record)
                    || (replaced ? !target.Initial || target.Record is not null || !ReferenceEquals(record.Type, target.Type) : !ReferenceEquals(record, target.Record))
                    || record.Binding.GameObject.SceneLifetime != target.SceneLifetime || record.Binding.GameObject.ObjectId != target.ObjectId
                    || record.Binding.GameObject.Guid != target.OwnerGuid || record.Binding.SavedScriptId != target.SavedScriptId)
                    return new(BridgeStatus.STALE_GENERATION, "The settings target identity changed.");
                Dictionary<ScriptFieldDescriptor, object?> live = CaptureSettings(record);
                if (replaced) {
                    if (SettingsHash(live) != replacement.Revision) return new(BridgeStatus.INVALID_ARGUMENT, "SETTINGS_CONFLICT: the re-add candidate changed.");
                } else if (!transaction.EverApplied) {
                    if (record.SettingsRevision != target.Counter || SettingsHash(live) != target.BeforeRevision)
                        return new(BridgeStatus.INVALID_ARGUMENT, "SETTINGS_CONFLICT: the settings changed after preview.");
                }
                Dictionary<ScriptFieldDescriptor, object?> values = SettingsLeafChanges.Merge(live, target.Changes, restore, check: transaction.EverApplied && !replaced);
                SettingsDocument.Validate(values, target.Type.TypeName);
                prepared.Add((target, record, currentId, values, live));
            }
            if (replacements.Keys.Any(id => !transaction.Targets.Any(target => target.Id == id))) throw new InvalidDataException("Unknown re-add target.");
            int written = 0;
            try {
                foreach (var item in prepared) { AssignSettings(item.Record.Instance, item.Values); written++; }
            } catch {
                for (int index = 0; index <= written && index < prepared.Count; index++) AssignSettings(prepared[index].Record.Instance, prepared[index].Rollback);
                throw;
            }
            foreach (var item in prepared) {
                if (item.Values.Count != 0) item.Record.SettingsRevision++;
                item.Target.Record = item.Record;
                item.Target.Id = item.Id;
            }
            transaction.Applied = !restore;
            transaction.EverApplied = true;
            CompactSettingsTransaction(transaction);
            return new(BridgeStatus.OK);
        } catch (Exception exception) { return new(BridgeStatus.INVALID_ARGUMENT, Describe(exception)); }
    }

    public ManagedRuntimeResult DiscardSettings(ulong generation, ulong token)
    {
        if (!IsPreparationThread()) return new(BridgeStatus.INVALID_SCOPE);
        if (m_settingsTransactions.TryGetValue(token, out SettingsTransaction? transaction) && transaction.Generation == generation) {
            m_settingsTransactionBytes -= transaction.Bytes;
            transaction.Preview.Dispose();
            transaction.CompactPreview?.Dispose();
            foreach (SettingsTarget target in transaction.Targets) foreach (SettingsLeafChanges.Change change in target.Changes) change.Dispose();
            m_settingsTransactions.Remove(token);
        }
        return new(BridgeStatus.OK);
    }
    void DiscardGenerationSettings(ulong generation)
    {
        foreach (ulong token in m_settingsTransactions.Where(pair => pair.Value.Generation == generation).Select(pair => pair.Key).ToArray()) DiscardSettings(generation, token);
    }
    void CompactSettingsTransaction(SettingsTransaction transaction)
    {
        if (transaction.CompactPreview is null) return;
        foreach (SettingsTarget target in transaction.Targets) { target.Before.Clear(); target.After.Clear(); }
        transaction.Preview.Dispose();
        transaction.Preview = transaction.CompactPreview;
        transaction.CompactPreview = null;
        m_settingsTransactionBytes -= transaction.Bytes;
        transaction.Bytes = transaction.CompactBytes;
        m_settingsTransactionBytes += transaction.Bytes;
    }

    static void InvokeCandidate(ScriptInstance record, Script candidate, ScriptCallback callback)
        => SettingsDocument.Invoke(record.Type, candidate, callback);
    static Dictionary<ScriptFieldDescriptor, object?> CaptureSettings(ScriptInstance record, Script? instance = null)
        => SettingsDocument.Capture(record.Type, instance ?? record.Instance);
    static Dictionary<ScriptFieldDescriptor, object?> CopySettings(Dictionary<ScriptFieldDescriptor, object?> values)
        => SettingsDocument.Copy(values);
    static void AssignSettings(Script instance, Dictionary<ScriptFieldDescriptor, object?> values) => SettingsDocument.Assign(instance, values);
    internal static string SettingsHash(Dictionary<ScriptFieldDescriptor, object?> values) => SettingsDocument.Hash(values);
    static string ValueHash(ScriptFieldDescriptor field, object? value) => SettingsDocument.FieldHash(field, value);
    static string SettingsJson(Dictionary<ScriptFieldDescriptor, object?> values) => SettingsDocument.Json(values);
    static Dictionary<string, SettingsReferenceSnapshot.Identity> ReferenceTable(Dictionary<ScriptFieldDescriptor, object?> values) => SettingsDocument.References(values);
    static ulong Id(JsonElement json) => json.ValueKind == JsonValueKind.String && ulong.TryParse(json.GetString(), NumberStyles.None, CultureInfo.InvariantCulture, out ulong id) && id != 0
        ? id : throw new InvalidDataException("Identity tokens must be nonzero decimal strings.");
    static void Keys(JsonElement json, params string[] allowed)
    {
        if (json.ValueKind != JsonValueKind.Object) throw new InvalidDataException("Expected an object.");
        HashSet<string> keys = new(StringComparer.Ordinal);
        foreach (JsonProperty property in json.EnumerateObject())
            if (!keys.Add(property.Name) || !allowed.Contains(property.Name, StringComparer.Ordinal)) throw new InvalidDataException("Unknown or duplicate transaction key.");
    }
}
