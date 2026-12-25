/// @file    IScriptNativeBridge.cs
/// @brief   Script API が Host へ依頼する native bridge の内部契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

internal interface IScriptNativeBridge
{
    long CreateRuntimeTexture(ScriptExecutionScope scope, int width, int height, RuntimeTextureFormat format, out ulong ownerObject)
    { ownerObject = 0; throw new NotSupportedException(); }
    bool UpdateRuntimeTexture(ScriptExecutionScope scope, ulong ownerObject, long texture, int x, int y, int width, int height,
        int rowPitch, ReadOnlySpan<byte> pixels) => throw new NotSupportedException();
    ComponentReferenceIdentity ResolveComponentReference(ScriptExecutionScope scope, ComponentReferenceIdentity identity) => throw new NotSupportedException();
    bool HasScriptEntry(ScriptExecutionScope scope, ulong objectId, string savedScriptId) => throw new NotSupportedException();
    bool HasInputAction(ScriptExecutionScope scope, string action, uint query) => throw new NotSupportedException();
    void SetVibration(ScriptExecutionScope scope, float lowFrequency, float highFrequency, float durationSeconds, int pad) => throw new NotSupportedException();
    string[] ReadInputNames(ScriptExecutionScope scope, uint query) => throw new NotSupportedException();
    CollectionReadResult ReadInputNames(ScriptExecutionScope scope, uint query, Span<string?> output)
    {
        string[] names = ReadInputNames(scope, query);
        if (output.Length < names.Length) return new(names.Length, 0);
        for (int index = 0; index < names.Length; ++index) output[index] = names[index];
        return new(names.Length, names.Length);
    }
    bool ReadComponent(ScriptExecutionScope scope, ulong objectId, uint kind) => throw new NotSupportedException();
    ulong ReadComponentLifetime(ScriptExecutionScope scope, ulong objectId, uint kind) => throw new NotSupportedException();
    long ReadObject(ScriptExecutionScope scope, ulong objectId, uint selector) => throw new NotSupportedException();
    string ReadObjectText(ScriptExecutionScope scope, ulong objectId, uint selector) => throw new NotSupportedException();
    void WriteObject(ScriptExecutionScope scope, ulong objectId, uint selector, long value, string text) => throw new NotSupportedException();
    bool ReadScriptEnabled(ScriptExecutionScope scope, ulong instanceId) => throw new NotSupportedException();
    void WriteScriptEnabled(ScriptExecutionScope scope, ulong instanceId, bool value) => throw new NotSupportedException();
    ulong AddComponent(ScriptExecutionScope scope, ulong objectId, uint kind, string typeName) => throw new NotSupportedException();
    bool RemoveComponent(ScriptExecutionScope scope, ulong objectId, uint kind, ulong instanceId) => throw new NotSupportedException();
    GameObject[] QueryObjects(ScriptExecutionScope scope, ulong root, uint scopeKind, string name, string tag, string prefabPart, bool includeInactive) => throw new NotSupportedException();
    ObjectQueryResult QueryObjectsInto(ScriptExecutionScope scope, ulong root, uint scopeKind, string name, string tag, string prefabPart, bool includeInactive, Span<GameObject?> output) => throw new NotSupportedException();
    void OwnObjects(ScriptExecutionScope scope, ulong instanceId, ReadOnlySpan<GameObject> objects) => throw new NotSupportedException();
    GameObject? ReadParent(ScriptExecutionScope scope, ulong objectId) => throw new NotSupportedException();
    bool SetParent(ScriptExecutionScope scope, ulong objectId, GameObject? parent) => throw new NotSupportedException();
    BatchResult SpawnMany(ScriptExecutionScope scope, string reference, bool prefab, ReadOnlySpan<SpawnPose> poses, Span<GameObject?> output) => throw new NotSupportedException();
    NativeServiceResult InvokeService(ScriptExecutionScope scope, ulong objectId, uint service, uint method, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text, GameObject? related, bool readOnly) => throw new NotSupportedException();
    /// @brief 値や文字列に分けず、まとまったバイト列を入力に取る書き込みの selector を呼ぶ。input はコピーせずに渡す。
    void WriteServiceBytes(ScriptExecutionScope scope, ulong objectId, uint service, uint method, ReadOnlySpan<byte> input) => throw new NotSupportedException();
    /// @brief まとまったバイト列を返す読み取りの selector を呼び、output をちょうど満たす。長さが違えば例外で、output は変わらない。
    void ReadServiceBytes(ScriptExecutionScope scope, ulong objectId, uint service, uint method, Span<byte> output) => throw new NotSupportedException();
    void WriteStoreString(ScriptExecutionScope scope, ulong objectId, uint service, string key, string value)
        => InvokeService(scope, objectId, service, 15, 0, [], [key, value], null, false);
    void WriteStoreDocument(ScriptExecutionScope scope, ulong objectId, uint service, string key, Type type, object? value) => throw new NotSupportedException();
    bool ReadStoreDocument(ScriptExecutionScope scope, ulong objectId, uint service, string key, Type type, object? defaults, out object? value)
    { value = null; throw new NotSupportedException(); }
    bool ReadMaterialValues(ScriptExecutionScope scope, ulong objectId, int slot, string property, Span<double> output, out CollectionReadResult capacity)
    { capacity = default; throw new NotSupportedException(); }
    double[]? ReadMaterialValues(ScriptExecutionScope scope, ulong objectId, int slot, string property) => throw new NotSupportedException();
    bool WriteMaterialValues(ScriptExecutionScope scope, ulong objectId, int slot, string property, ReadOnlySpan<double> values) => throw new NotSupportedException();
    CollectionReadResult ReadBlendWeights(ScriptExecutionScope scope, ulong objectId, Span<BlendWeight> output) => throw new NotSupportedException();
    Quaternion ReadPhysicsRotation(ScriptExecutionScope scope, ulong objectId) => throw new NotSupportedException();
    void WritePhysicsRotation(ScriptExecutionScope scope, ulong objectId, Quaternion value) => throw new NotSupportedException();
    bool RaycastFiltered(ScriptExecutionScope scope, Vector3 origin, Vector3 direction, float maxDistance, PhysicsQueryOptions options, out RaycastHit hit) => throw new NotSupportedException();
    bool WheelContact(ScriptExecutionScope scope, ulong objectId, ulong lifetime, Vector3 origin, Vector3 direction, PhysicsQueryOptions options, out RaycastHit hit) => throw new NotSupportedException();
    bool SphereCastFiltered(ScriptExecutionScope scope, Vector3 center, float radius, Vector3 direction, float maxDistance, PhysicsQueryOptions options, out RaycastHit hit) => throw new NotSupportedException();
    RaycastHit[] RaycastAllFiltered(ScriptExecutionScope scope, Vector3 origin, Vector3 direction, float maxDistance, PhysicsQueryOptions options) => throw new NotSupportedException();
    GameObject[] OverlapSphereFiltered(ScriptExecutionScope scope, Vector3 center, float radius, PhysicsQueryOptions options) => throw new NotSupportedException();
    bool IsAlive(ScriptExecutionScope scope, ulong objectId);
    Vector3 ReadPosition(ScriptExecutionScope scope, ulong objectId, bool world);
    void WritePosition(ScriptExecutionScope scope, ulong objectId, Vector3 value, bool world);
    void TranslateLocal(ScriptExecutionScope scope, ulong objectId, Vector3 delta);
    Quaternion ReadRotation(ScriptExecutionScope scope, ulong objectId, bool world);
    void WriteLocalRotation(ScriptExecutionScope scope, ulong objectId, Quaternion value);
    void WriteWorldRotation(ScriptExecutionScope scope, ulong objectId, Quaternion value);
    Vector3 ReadLocalScale(ScriptExecutionScope scope, ulong objectId);
    void WriteLocalScale(ScriptExecutionScope scope, ulong objectId, Vector3 value);
    Vector3 ReadDirection(ScriptExecutionScope scope, ulong objectId, uint direction);
    void Rotate(ScriptExecutionScope scope, ulong objectId, Vector3 axis, float degrees);
    void LookAt(ScriptExecutionScope scope, ulong objectId, Vector3 worldTarget);
    bool ReadKey(ScriptExecutionScope scope, KeyCode key, uint state);
    float ReadAction(ScriptExecutionScope scope, string action, uint state);
    float DeltaSeconds(ScriptExecutionScope scope);
    ulong ResolveGameObject(ulong generation, ulong instanceId, ulong ownerId, string guid);
    ulong[] GetManagedComponents(ScriptExecutionScope scope, ulong objectId);
    /// @return 必要な ID 数。容量不足時は destination を変更しない。
    int GetManagedComponents(ScriptExecutionScope scope, ulong objectId, Span<ulong> destination)
    {
        ulong[] values = GetManagedComponents(scope, objectId);
        if (values.Length <= destination.Length) values.AsSpan().CopyTo(destination);
        return values.Length;
    }
    ManagedComponentPage ReadManagedComponents(ScriptExecutionScope scope, ulong objectId, uint offset, Span<ulong> destination)
    {
        if (destination.IsEmpty) throw new ArgumentException("A component page requires output capacity.", nameof(destination));
        ulong[] values = GetManagedComponents(scope, objectId);
        if (offset > values.Length) throw new ArgumentOutOfRangeException(nameof(offset));
        int count = Math.Min(destination.Length, values.Length - (int)offset);
        values.AsSpan((int)offset, count).CopyTo(destination);
        uint next = checked(offset + (uint)count);
        return new(count, next, next == values.Length);
    }
    string GetObjectName(ScriptExecutionScope scope, ulong objectId);
    GameObject? FindByName(ScriptExecutionScope scope, string name, bool includeInactive);
    GameObject? FindChild(ScriptExecutionScope scope, ulong objectId, ReadOnlySpan<string> names, bool includeInactive);
    BatchResult TranslateWorld(ScriptExecutionScope scope, ReadOnlySpan<GameObject> objects, Vector3 displacement, bool activeOnly);
    BatchResult ReadWorldPositions(ScriptExecutionScope scope, ReadOnlySpan<GameObject> objects, Span<Vector3> positions, Span<ObjectStatus> statuses);
    BatchResult SetWorldPositions(ScriptExecutionScope scope, ReadOnlySpan<GameObject> objects, ReadOnlySpan<Vector3> positions, Span<ObjectStatus> statuses);
    GameObject? CreateObject(ScriptExecutionScope scope, string name, Vector3 position, Quaternion rotation, bool usePose);
    GameObject? InstantiateObject(ScriptExecutionScope scope, string prefab, Vector3 position, Quaternion rotation, bool usePose);
    bool CanCreate(ScriptExecutionScope scope, int count);
    bool DestroyObject(ScriptExecutionScope scope, ulong objectId, float delay);
    BatchResult DestroyObjects(ScriptExecutionScope scope, ReadOnlySpan<GameObject?> objects, float delay);
    Vector3 ReadPhysicsVector(ScriptExecutionScope scope, ulong objectId, uint selector);
    float ReadPhysicsScalar(ScriptExecutionScope scope, ulong objectId, uint selector);
    bool ReadPhysicsFlag(ScriptExecutionScope scope, ulong objectId, uint selector);
    void WritePhysicsVector(ScriptExecutionScope scope, ulong objectId, uint selector, Vector3 value);
    void WritePhysicsScalar(ScriptExecutionScope scope, ulong objectId, uint selector, float value);
    void WritePhysicsFlag(ScriptExecutionScope scope, ulong objectId, uint selector, bool value);
    void PhysicsBodyCommand(ScriptExecutionScope scope, ulong objectId, uint command, Vector3 value, Vector3 point, uint axes);
    Vector3 ReadWorldGravity(ScriptExecutionScope scope);
    bool LayersCollide(ScriptExecutionScope scope, int a, int b);
    bool Raycast(ScriptExecutionScope scope, Vector3 origin, Vector3 direction, float maxDistance, out RaycastHit hit);
    bool SphereCast(ScriptExecutionScope scope, Vector3 center, float radius, Vector3 direction, float maxDistance, out RaycastHit hit);
    RaycastHit[] RaycastAll(ScriptExecutionScope scope, Vector3 origin, Vector3 direction, float maxDistance);
    CollectionReadResult ReadRaycastAll(ScriptExecutionScope scope, Vector3 origin, Vector3 direction, float maxDistance,
        Span<RaycastHit> output, PhysicsQueryOptions? options) => throw new NotSupportedException();
    GameObject[] OverlapSphere(ScriptExecutionScope scope, Vector3 center, float radius);
    CollectionReadResult ReadOverlapSphere(ScriptExecutionScope scope, Vector3 center, float radius,
        Span<GameObject> output, PhysicsQueryOptions? options) => throw new NotSupportedException();
    CollectionReadResult ReadDisplayResolutions(ScriptExecutionScope scope, ulong objectId, Span<DisplayResolution> output) => throw new NotSupportedException();
    bool ConnectJointChain(ScriptExecutionScope scope, ulong objectId, ReadOnlySpan<GameObject> targets, float distance, int iterations) => throw new NotSupportedException();
}
