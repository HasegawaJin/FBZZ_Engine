/// @file    ArraySchemaAndReferenceCommitTests.cs
/// @brief   配列スキーマの往復・設定の原子的な反映・native 参照問い合わせの容量を実 Host で検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using Fbzz;
using Fbzz.ManagedHost;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;

namespace Fbzz.ManagedTests;

internal static class ArraySchemaAndReferenceCommitTests
{
    internal static (string Name, Action Test)[] Cases =>
    [
        ("ArraySchemaAndBinaryRoundtrip", ArraySchemaAndBinaryRoundtrip),
        ("AtomicConfigureAndRequiredReferences", AtomicConfigureAndRequiredReferences),
        ("NativeReferenceQueryUsesOutputCapacity", NativeReferenceQueryUsesOutputCapacity)
    ];

    /// @brief Array schema and binary round trip.
    static void ArraySchemaAndBinaryRoundtrip()
    {
        using ManagedTestWorld world = new();
        ulong id = world.Create("ManagedFixtures.ReferenceComponent");
        ScriptTypeDescriptor type = world.Type("ManagedFixtures.ReferenceComponent");
        Script instance = world.Instance(id);
        foreach (ScriptFieldDescriptor field in type.Fields.Where((ScriptFieldDescriptor value) => value.IsArray))
        {
            Array original = (Array)field.Read(instance)!;
            byte[] encoded = ScriptFieldCodec.EncodeArray(original, field.ElementKind);
            Array restored = ScriptFieldCodec.DecodeArray(encoded, field, (string guid) => new GameObject(0, 1, guid));
            Program.Check(original.Cast<object?>().SequenceEqual(restored.Cast<object?>()), "Every supported one-dimensional array must retain its declared values and element type.");
            Program.Check(!field.TryWrite(instance, null), "A null array must remain distinct from an empty array and be rejected.");
        }
        ScriptFieldDescriptor weights = Program.Field(type, "weights");
        Program.Check(!weights.TryWrite(instance, new float[] { float.NaN }) && !weights.TryWrite(instance, new float[] { 11f }), "Array constraints must validate every numeric element.");
        Program.Check(!Program.Field(type, "labels").TryWrite(instance, new string[] { null! }), "String arrays must reject null elements.");
        ScriptFieldDescriptor targets = Program.Field(type, "targets");
        GameObject[] references = [new GameObject(202, 1, "target-guid"), null!, new GameObject(0, 1, "missing-guid"), new GameObject(202, 1, "target-guid")];
        byte[] payload = ScriptFieldCodec.EncodeArray(references, targets.ElementKind);
        GameObject[] decoded = (GameObject[])ScriptFieldCodec.DecodeArray(payload, targets, (string guid) => new GameObject(guid == "target-guid" ? 202UL : 0, 1, guid));
        Program.Check(decoded.Length == 4 && decoded[1] is null && decoded[2].Guid == "missing-guid"
            && decoded[0].Guid == decoded[3].Guid, "Reference arrays must preserve order, duplicates, null and missing GUID slots.");
        byte[] malformed = [.. payload, 0];
        Program.Throws<InvalidDataException>(() => ScriptFieldCodec.DecodeArray(malformed, targets, (string guid) => new GameObject(0, 1, guid)));
    }

    /// @brief A preview must validate every field without requiring a user getter.
    static void AtomicConfigureAndRequiredReferences()
    {
        using ManagedTestWorld world = new();
        ulong id = world.Create("ManagedFixtures.ReferenceComponent");
        ScriptTypeDescriptor type = world.Type("ManagedFixtures.ReferenceComponent");
        Script instance = world.Instance(id);
        const string valid = "{\"target\":\"target-guid\",\"targets\":[\"target-guid\",null,\"missing-guid\",\"target-guid\"],\"counts\":[3,-2],\"weights\":[1,2],\"toggles\":[false,true],\"labels\":[\"日本語\",\"second\"],\"offsets\":[[1,2,3]],\"modes\":[0,1]}";
        Program.Check(world.Runtime.ValidateFields(1, id, valid).Success, "A preview must validate every field without requiring a user getter.");
        Program.Check(Program.Field(type, "target").Read(instance) is null, "Preview must leave the live instance unchanged.");
        Program.Check(Program.CommitFields(world.Runtime, 1, id, valid).Success, "A validated batch must apply directly to the existing instance.");
        GameObject[] targets = (GameObject[])Program.Field(type, "targets").Read(instance)!;
        Program.Check(targets[1] is null && targets[2].ObjectId == 0 && targets[2].Guid == "missing-guid", "Missing references must not become CLR null.");
        Program.Check(!Program.CommitFields(world.Runtime, 1, id, "{\"counts\":[99],\"weights\":[50]}").Success, "One invalid field must reject the entire batch.");
        Program.Check(((int[])Program.Field(type, "counts").Read(instance)!).SequenceEqual([3, -2]), "Invalid batches must not leave earlier writes applied.");
        Program.Check(!Program.CommitFields(world.Runtime, 1, id, "{\"counts\":[99],\"counts\":[88]}").Success, "Duplicate JSON keys must not silently select a value.");

        ulong requiredId = world.Create("ManagedFixtures.RequiredComponent");
        Program.Check(!world.Runtime.ValidateReferences(1, requiredId).Success, "Default missing RequiredReference must block restoration, without rejecting the type catalog.");
        Program.Check(!world.Runtime.ValidateFields(1, requiredId, "{\"target\":\"missing-guid\"}").Success, "Unresolved required GUIDs must be rejected.");
        Program.Check(world.Runtime.ValidateFields(1, requiredId, "{\"target\":\"target-guid\"}").Success
            && Program.CommitFields(world.Runtime, 1, requiredId, "{\"target\":\"target-guid\"}").Success, "A live required reference must configure.");
        Script required = world.Instance(requiredId);
        ScriptFieldDescriptor targetField = Program.Field(world.Type("ManagedFixtures.RequiredComponent"), "target");
        GameObject old = (GameObject)targetField.Read(required)!;
        world.Bridge.Alive.Remove(202);
        world.Bridge.Alive.Add(303);
        world.Bridge.Guids["target-guid"] = 303;
        int resolves = world.Bridge.ResolveCount;
        Program.Check(!world.Runtime.ValidateReferences(1, requiredId).Success && world.Bridge.ResolveCount == resolves,
            "Required validation must inspect the old token without resolving its GUID again.");
        Program.Check(old.ObjectId == 202 && ((GameObject)targetField.Read(required)!).ObjectId == 202, "Same-GUID recreation must not revive retained wrappers.");
        Program.Check(Program.CommitFields(world.Runtime, 1, requiredId, "{\"target\":\"target-guid\"}").Success
            && ((GameObject)targetField.Read(required)!).ObjectId == 202 && world.Bridge.ResolveCount == resolves,
            "An unchanged GUID in a production write must keep its retained token without resolving it again.");
        Program.Check(Program.CommitFields(world.Runtime, 1, requiredId, "{\"target\":\"target-guid\"}", ["/target"]).Success
            && ((GameObject)targetField.Read(required)!).ObjectId == 303, "Only an explicit rebind may resolve a recreated GUID.");
        Program.Check(Program.CommitFields(world.Runtime, 1, requiredId, "{\"target\":null}").Success
            && !world.Runtime.ValidateReferences(1, requiredId).Success, "Internal Undo restoration must restore an earlier missing required field without permitting normal publication.");
        Program.Check(!Program.CommitFields(world.Runtime, 1, id, "{\"weights\":[50]}").Success,
            "Snapshot restoration must retain numeric and structural validation.");
        ulong arrayId = world.Create("ManagedFixtures.RequiredArrayComponent");
        Program.Check(!world.Runtime.ValidateFields(1, arrayId, "{\"targets\":[]}").Success
            && !world.Runtime.ValidateFields(1, arrayId, "{\"targets\":[null]}").Success, "Required arrays must be nonempty with every element live.");
        Program.Check(world.Runtime.ValidateFields(1, arrayId, "{\"targets\":[\"owner-101\",\"target-guid\"]}").Success
            && Program.CommitFields(world.Runtime, 1, arrayId, "{\"targets\":[\"owner-101\",\"target-guid\"]}").Success, "Required reference arrays must accept an ordered live set.");
    }

    static int s_referenceQueryCalls;

    static unsafe void NativeReferenceQueryUsesOutputCapacity()
    {
        s_referenceQueryCalls = 0;
        BridgeRequest initialize = new()
        {
            AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.INITIALIZE, Generation = BridgeAbi.SCHEMA_HASH,
            Index = (uint)sizeof(BridgeRequest), Flags = (uint)sizeof(BridgeReply),
            Integer = (long)(nint)(delegate* unmanaged[Cdecl]<BridgeRequest*, BridgeReply*, int>)&ReferenceNativeDispatch
        };
        Program.Check(Dispatch(initialize).Status == BridgeStatus.OK, "The reference bridge regression must initialize the real Host entrypoint.");
        try
        {
            BridgeRequest load = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.LOAD_CANDIDATE, Generation = 700, Flags = BridgeAbi.INTERNAL_MODE };
            Program.Check(Dispatch(load, Program.FixturePath("V1")).Status == BridgeStatus.OK, "The real Host must load its normal reference fixture.");
            BridgeRequest create = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.CREATE, Generation = 700, OwnerId = 101 };
            BridgeReply created = Dispatch(create, "ManagedFixtures.ReferenceComponent\n11111111-1111-4111-8111-111111111111");
            Program.Check(created.Status == BridgeStatus.OK, "The reference fixture must construct.");
            BridgeRequest bind = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.BIND_OWNER, Generation = 700, InstanceId = created.InstanceId, OwnerId = 101, Integer = 101, CallId = 1 };
            Program.Check(Dispatch(bind, "owner-101\n22222222-2222-4222-8222-222222222222").Status == BridgeStatus.OK, "The reference fixture must bind before preparation.");
            string guid = new('g', 300);
            Program.Check(CommitFields(created.InstanceId, JsonSerializer.Serialize(new { target = guid })) && s_referenceQueryCalls == 2,
                "Read-only GUID queries must allocate output capacity and retry a larger native payload exactly once.");
            Program.Check(CommitFields(created.InstanceId, "{\"counts\":[9]}") && s_referenceQueryCalls == 2,
                "Unrelated field deltas must preserve retained reference identity without resolving GUIDs again.");
            BridgeRequest read = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.READ_FIELD, Generation = 700, InstanceId = created.InstanceId };
            byte[] output = new byte[300];
            BridgeReply restored = Dispatch(read, "target", output);
            Program.Check(restored.Status == BridgeStatus.OK && restored.Integer == 202 && Encoding.UTF8.GetString(output) == guid,
                "The saved GUID and opaque resolved identity must survive the real managed ABI.");
        }
        finally
        {
            BridgeRequest shutdown = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.SHUTDOWN };
            Program.Check(Dispatch(shutdown).Status == BridgeStatus.OK, "The regression Host session must release after execution.");
        }
    }

    /// @brief 本番の設定書き込み経路 (GET_SETTINGS_SNAPSHOT、PREPARE_SETTINGS、COMMIT_SETTINGS) で field の差分を 1 件確定する。
    /// @param[in] instanceId 対象の個体 ID。
    /// @param[in] fieldsJson 書き込む field の JSON object。
    /// @return 準備と確定がともに成功したとき true。
    static bool CommitFields(ulong instanceId, string fieldsJson)
    {
        BridgeRequest snapshot = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.GET_SETTINGS_SNAPSHOT, Generation = 700, InstanceId = instanceId };
        byte[] page = new byte[65536];
        BridgeReply snapshotReply = Dispatch(snapshot, "", page);
        if (snapshotReply.Status != BridgeStatus.OK)
        {
            return false;
        }
        using JsonDocument document = JsonDocument.Parse(new ReadOnlyMemory<byte>(page, 0, (int)snapshotReply.OutputBytes));
        string revision = document.RootElement.GetProperty("revision").GetString()!;
        using JsonDocument fields = JsonDocument.Parse(fieldsJson);
        string request = JsonSerializer.Serialize(new { targets = new[] { new { instanceId = instanceId.ToString(), expectedRevision = revision, fields = fields.RootElement } } });
        BridgeRequest prepare = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.PREPARE_SETTINGS, Generation = 700 };
        BridgeReply prepared = Dispatch(prepare, request);
        if (prepared.Status != BridgeStatus.OK)
        {
            return false;
        }
        BridgeRequest commit = new() { AbiVersion = BridgeAbi.VERSION, Op = BridgeOp.COMMIT_SETTINGS, Generation = 700, Integer = prepared.Integer };
        return Dispatch(commit).Status == BridgeStatus.OK;
    }

    static unsafe BridgeReply Dispatch(BridgeRequest request, string input = "", byte[]? output = null)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(input);
        fixed (byte* inputPointer = bytes)
        fixed (byte* outputPointer = output)
        {
            request.Input = inputPointer; request.InputBytes = (uint)bytes.Length;
            request.Output = outputPointer; request.OutputCapacity = (uint)(output?.Length ?? 0);
            BridgeReply reply = default;
            int status = EntryPoint.DispatchManaged(ref request, ref reply);
            Program.Check(status == (int)reply.Status, "The real ABI must keep status and return code consistent.");
            return reply;
        }
    }

    /// @note 実 native と同じ GUID 出力契約を使い、capacity 不足では書き込まず同じ token を返す。
    [UnmanagedCallersOnly(CallConvs = new Type[] { typeof(CallConvCdecl) })]
    static unsafe int ReferenceNativeDispatch(BridgeRequest* request, BridgeReply* reply)
    {
        if (request is null || reply is null) return (int)BridgeStatus.INVALID_ARGUMENT;
        *reply = default;
        if (request->Op == BridgeOp.RESOLVE_GUID)
        {
            s_referenceQueryCalls++;
            reply->ValueKind = ScriptFieldKind.GAME_OBJECT; reply->Integer = 202; reply->CallId = 1;
            reply->OutputBytes = request->InputBytes;
            if (request->OutputCapacity < request->InputBytes || request->Output is null) reply->Status = BridgeStatus.BUFFER_TOO_SMALL;
            else new ReadOnlySpan<byte>(request->Input, (int)request->InputBytes).CopyTo(new Span<byte>(request->Output, (int)request->InputBytes));
        }
        else if (request->Op == BridgeOp.OBJECT_IS_ALIVE) reply->Integer = request->Integer == 202 ? 1 : 0;
        else reply->Status = BridgeStatus.UNSUPPORTED;
        return (int)reply->Status;
    }
}
