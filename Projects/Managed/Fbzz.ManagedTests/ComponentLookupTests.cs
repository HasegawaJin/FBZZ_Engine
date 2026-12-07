/// @file    ComponentLookupTests.cs
/// @brief   Component の検索・ページング・Script 寿命・呼び出し元スコープの検証。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.IO;
using System.Linq;
using System.Reflection;
using Fbzz;
using Fbzz.ManagedHost;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

namespace Fbzz.ManagedTests;

internal static class ComponentLookupTests
{
    internal static (string Name, Action Test)[] Cases =>
    [
        ("LiveLookupBindsOnlyCurrentSceneMetadata", LiveLookupBindsOnlyCurrentSceneMetadata),
        ("RetainedLookupAndCallerScope", RetainedLookupAndCallerScope),
        ("ManagedComponentPagingContracts", ManagedComponentPagingContracts),
        ("ManagedComponentMalformedCopyPagePreservesCaller", ManagedComponentMalformedCopyPagePreservesCaller),
        ("ScriptLifetimeIsDistinctFromObjectLifetime", ScriptLifetimeIsDistinctFromObjectLifetime),
        ("NamedLookupAndMovementHelpers", NamedLookupAndMovementHelpers),
        ("PlainHelperUsesCallerScope", PlainHelperUsesCallerScope),
        ("UtilityLookupRetainsGenerationIdentity", UtilityLookupRetainsGenerationIdentity)
    ];

    /// @brief Live lookup binds only current scene metadata.
    static void LiveLookupBindsOnlyCurrentSceneMetadata()
    {
        using ManagedTestWorld world = new();
        ulong caller = world.Create("ManagedFixtures.LifecycleComponent");
        Program.Check(world.Runtime.CreateInstance(1, "ManagedFixtures.HealthComponent", 202, out ulong targetId).Success, "The target must start as a constructed but unbound Script.");
        Program.Check(world.Runtime.LoadCandidate(Program.FixturePath("V2"), 2, internalMode: true).Success, "The fixture must include a separate live candidate generation.");
        Program.Check(world.Runtime.CreateInstance(2, "ManagedFixtures.HealthComponent", 202, out ulong candidateId).Success, "The candidate metadata must remain unbound.");
        world.Bridge.Components[202] = [targetId];
        world.Bridge.DuringTranslate = () =>
        {
            Program.Check(world.Runtime.BindOwner(2, candidateId, 202, 202, 1, "target-guid").Status == BridgeStatus.INVALID_SCOPE
                && world.Runtime.BindOwner(1, targetId, 202, 202, 2, "target-guid").Status == BridgeStatus.INVALID_SCOPE
                && world.Runtime.BindOwner(1, targetId, 202, 0, 0, "").Status == BridgeStatus.INVALID_SCOPE,
                "Live metadata binding must reject other generations, scenes and detached targets.");
            Program.Check(world.Runtime.PrepareSettings(1, "{\"targets\":[{\"instanceId\":\"" + targetId + "\",\"expectedRevision\":\"\",\"fields\":{\"health\":5}}]}", out _).Status == BridgeStatus.INVALID_SCOPE,
                "The metadata exception must not authorize setting writes during a callback.");
            Program.Check(world.Runtime.BindOwner(1, targetId, 202, 202, 1, "target-guid").Success,
                "Native lookup must be able to bind an unstarted target inside the current caller scope.");
            GameObject target = new(202, 1, "target-guid");
            Script? found = target.GetComponent<Script>();
            Program.Check(found is not null && ReferenceEquals(found, world.Instance(targetId)) && found.IsAlive,
                "Typed lookup must return the bound Script without requiring its own callback to have started.");
            Program.Check(ScriptApiRuntime.Current?.OwnerId == 101, "Metadata binding must preserve the caller scope.");
        };
        world.Invoke(caller, ScriptCallback.UPDATE);
        world.Bridge.DuringTranslate = null;
    }

    /// @brief An empty caller buffer must report the full collection beyond4096.
    static void ManagedComponentPagingContracts()
    {
        using ManagedTestWorld world = new();
        ulong caller = world.Create("ManagedFixtures.ReferenceComponent");
        Program.Check(Program.CommitFields(world.Runtime, 1, caller, "{\"target\":\"target-guid\"}").Success, "The paging caller must connect its translate target.");
        const int total = 4103;
        ulong[] ids = new ulong[total];
        for (int index = 0; index < total; index++) ids[index] = world.Create("ManagedFixtures.HealthComponent", 202, 202, "target-guid");
        world.Bridge.Components[202] = ids;
        GameObject target = new(202, 1, "target-guid");
        Script sentinel = world.Instance(caller);
        Script?[] shortOutput = new Script?[total - 1]; Array.Fill(shortOutput, sentinel);
        Script?[] exact = new Script?[total + 1]; exact[total] = sentinel;
        world.Bridge.DuringTranslate = () => {
            CollectionReadResult count = target.GetComponents<Script>(Span<Script?>.Empty);
            Program.Check(count.Required == total && count.Written == 0, "An empty caller buffer must report the full collection beyond4096.");
            CollectionReadResult insufficient = target.GetComponents<Script>(shortOutput);
            Program.Check(insufficient.Required == total && insufficient.Written == 0 && shortOutput.All(value => ReferenceEquals(value, sentinel)),
                "Insufficient caller capacity must leave every sentinel unchanged.");
            CollectionReadResult copied = target.GetComponents<Script>(exact);
            Program.Check(copied.Required == total && copied.Written == total && copied.Complete && ReferenceEquals(exact[total], sentinel),
                "Adequate caller capacity must copy every match while preserving the unused tail.");
            for (int index = 0; index < total; index++) Program.Check(ReferenceEquals(exact[index], world.Instance(ids[index])), "Paged lookup must preserve ScriptEntry order.");
            for (int index = 0; index < 10; index++) target.GetComponents<Script>(exact);
            long before = GC.GetAllocatedBytesForCurrentThread();
            for (int index = 0; index < 100; index++) target.GetComponents<Script>(exact);
            long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
            Program.Check(allocated == 0, "Warm caller-buffer component lookup must not allocate temporary collections.");
            Program.Check(target.GetComponents<Script>().Length == total && ReferenceEquals(target.GetComponent<Script>(), exact[0]),
                "Ordinary collection lookup returns all matches and singleton lookup returns the first.");
        };
        world.Invoke(caller, ScriptCallback.UPDATE);
        world.Bridge.DuringTranslate = null;
    }

    /// @brief Managed component malformed copy page preserves caller.
    static void ManagedComponentMalformedCopyPagePreservesCaller()
    {
        MalformedComponentBridge bridge = new();
        using ManagedTestWorld world = new(bridge);
        ulong caller = world.Create("ManagedFixtures.ReferenceComponent");
        Program.Check(Program.CommitFields(world.Runtime, 1, caller, "{\"target\":\"target-guid\"}").Success, "The caller must enter a real synchronous scope.");
        ulong[] ids = new ulong[65];
        for (int index = 0; index < ids.Length; index++) ids[index] = world.Create("ManagedFixtures.HealthComponent", 202, 202, "target-guid");
        bridge.Components[202] = ids;
        Script sentinel = world.Instance(caller);
        Script?[] output = new Script?[66]; Array.Fill(output, sentinel);
        bridge.DuringTranslate = () => {
            GameObject target = new(202, 1, "target-guid");
            bridge.PageCalls = 0; bridge.FailPage = 4;
            Program.Throws<InvalidDataException>(() => target.GetComponents<Script>(output));
            Program.Check(bridge.PageCalls == 4 && output.All(value => ReferenceEquals(value, sentinel)),
                "A malformed second copy page after a valid full count and first copy page must leave the entire caller unchanged.");
            bridge.PageCalls = 0; bridge.FailPage = 0;
            Program.Check(target.GetComponents<Script>(output).Written == ids.Length && ReferenceEquals(output[^1], sentinel),
                "The pooled staging buffer must remain usable after failure and preserve the caller tail.");
        };
        world.Invoke(caller, ScriptCallback.UPDATE);
        bridge.DuringTranslate = null;
    }

    sealed class MalformedComponentBridge : Program.RecordingBridge, IScriptNativeBridge
    {
        internal int PageCalls, FailPage;
        public ManagedComponentPage ReadManagedComponents(ScriptExecutionScope scope, ulong objectId, uint offset, Span<ulong> output)
        {
            PageCalls++;
            ulong[] ids = Components[objectId];
            int written = Math.Min(output.Length, ids.Length - checked((int)offset));
            ids.AsSpan((int)offset, written).CopyTo(output);
            if (PageCalls == FailPage) return new(written, offset, false);
            uint next = offset + (uint)written;
            return new(written, next, next == ids.Length);
        }
    }

    /// @brief Typed lookup must preserve ScriptEntry order and include stopped entries.
    static void RetainedLookupAndCallerScope()
    {
        using ManagedTestWorld world = new();
        ulong caller = world.Create("ManagedFixtures.ReferenceComponent");
        ulong first = world.Create("ManagedFixtures.HealthComponent", 202, 202, "target-guid");
        ulong second = world.Create("ManagedFixtures.HealthComponent", 202, 202, "target-guid");
        world.Bridge.Components[202] = [second, first];
        world.Runtime.TryInstance(1, second, out ManagedScriptRuntime.ScriptInstance? secondRecord);
        secondRecord!.Faulted = true;
        Program.Check(Program.CommitFields(world.Runtime, 1, caller, "{\"target\":\"target-guid\"}").Success, "The caller must connect to another GameObject.");
        world.Invoke(caller, ScriptCallback.AWAKE);
        Script instance = world.Instance(caller);
        ScriptTypeDescriptor type = world.Type("ManagedFixtures.ReferenceComponent");
        Component cached = (Component)Program.Field(type, "m_cachedHealth").Read(instance)!;
        Program.Check(ReferenceEquals(cached, world.Instance(second)), "Typed lookup must preserve ScriptEntry order and include stopped entries.");
        world.Bridge.DuringTranslate = () =>
        {
            world.Bridge.DuringTranslate = null;
            cached.GetType().GetMethod("Move")!.Invoke(cached, [new Vector3(0f, 1f, 0f)]);
            Program.Check(ScriptApiRuntime.Current?.OwnerId == 101, "A normal callee method must retain the caller scope.");
            GameObject target = (GameObject)Program.Field(type, "target").Read(instance)!;
            Program.Check(target.GetComponents<Script>().Length == 2, "GetComponents must return every matching Script in order.");
        };
        world.Invoke(caller, ScriptCallback.UPDATE);
        Program.Check(Equals(Program.Field(world.Type("ManagedFixtures.HealthComponent"), "health").Read(world.Instance(second)), 7)
            && Equals(Program.Field(world.Type("ManagedFixtures.HealthComponent"), "health").Read(world.Instance(first)), 10), "The first matching CLR instance must receive the ordinary public call.");
        Program.Check(world.Bridge.LastOwner == 101 && world.Bridge.LastObject == 202, "Callee-owned Transform must use caller authority and a separate target ID.");
        GameObject oldTarget = (GameObject)Program.Field(type, "target").Read(instance)!;
        Program.Throws<InvalidOperationException>(() => { _ = oldTarget.IsAlive; });
        world.Bridge.Alive.Remove(202);
        world.Bridge.Alive.Add(303);
        world.Bridge.Guids["target-guid"] = 303;
        world.Invoke(caller, ScriptCallback.UPDATE);
        Program.Check(Equals(Program.Field(type, "cachedTargetAlive").Read(instance), false)
            && Equals(Program.Field(type, "cachedTransformAlive").Read(instance), false)
            && Equals(Program.Field(type, "cachedHealthAlive").Read(instance), false), "Cached GO, Transform and Script must all observe native target destruction.");
        Program.Check(Program.Field(type, "moveCached").TryWrite(instance, true), "The failure fixture must enable an explicit stale cache operation.");
        Program.Check(world.Runtime.TryInvoke(1, caller, 101, 1, ScriptCallback.UPDATE).Status == BridgeStatus.CALLBACK_FAILED, "Stale native access must stop the caller entry instead of changing a replacement entity.");
    }

    /// @brief Script lifetime is distinct from object lifetime.
    static void ScriptLifetimeIsDistinctFromObjectLifetime()
    {
        using ManagedTestWorld world = new();
        ulong oldId = world.Create("ManagedFixtures.HealthComponent");
        Script old = world.Instance(oldId);
        GameObject owner = old.Binding!.GameObject;
        Transform retainedTransform = owner.Transform;
        Program.Check(world.Runtime.LoadCandidate(Program.FixturePath("V2"), 2, internalMode: true).Success, "The fixture must keep both code generations live before retirement.");
        Program.Check(world.Runtime.CreateInstance(2, "ManagedFixtures.LifecycleComponent", 101, out ulong currentId).Success, "The new caller must construct.");
        Program.BindFixture(world.Runtime, 2, currentId);
        Program.Check(world.Runtime.CreateInstance(2, "ManagedFixtures.HealthComponent", 202, out ulong foreignId).Success, "The foreign scene receiver must construct.");
        Program.BindFixture(world.Runtime, 2, foreignId, 202, 202, "target-guid", scene: 2);
        world.Runtime.TryInstance(2, currentId, out ManagedScriptRuntime.ScriptInstance? current);
        world.Runtime.TryInstance(2, foreignId, out ManagedScriptRuntime.ScriptInstance? foreign);
        world.Bridge.DuringTranslate = () =>
        {
            Program.Check(!old.IsAlive && !foreign!.Instance.IsAlive && current!.Instance.IsAlive,
                "A Script must match the current code generation and caller scene, even before its old registration retires.");
            Program.Check(owner.IsAlive && retainedTransform.IsAlive, "GameObject and Transform lifetime must remain independent of code generations.");
            Program.Throws<InvalidOperationException>(() => { _ = old.Transform; });
            retainedTransform.TranslateWorld(new Vector3(0f, 1f, 0f));
        };
        ManagedRuntimeResult invoked = world.Runtime.TryInvoke(2, currentId, 101, 1, ScriptCallback.UPDATE);
        Program.Check(invoked.Success, invoked.Message);
        world.Bridge.DuringTranslate = null;
    }

    /// @brief Authoring lookup must expose readable names without requiring GUID syntax.
    static void NamedLookupAndMovementHelpers()
    {
        using ManagedTestWorld world = new();
        ulong id = world.Create("ManagedFixtures.LifecycleComponent");
        Script instance = world.Instance(id);
        Transform? retained = null;
        world.Bridge.DuringTranslate = () =>
        {
            world.Bridge.DuringTranslate = null;
            Program.Check(instance.Scene.TryFind("Target", out GameObject? target) && target.Name == "Target", "Authoring lookup must expose readable names without requiring GUID syntax.");
            Program.Check(!instance.Scene.TryFind("Missing", out GameObject? missing) && missing is null, "Missing named lookups must clear their output.");
            Program.Throws<InvalidOperationException>(() => instance.Scene.TryFind("Ambiguous", out _));
            GameObject found = target ?? throw new InvalidOperationException("The named lookup fixture is missing.");
            Program.Check(found.TryFindChild(["Visual", "Weapon"], out GameObject? child) && child.Name == "Weapon", "Child lookup must consume explicit name segments.");
            retained = found.Transform;
            retained.MoveTowardsWorld(new Vector3(10f, 0f, 0f), 3f, 2f);
            retained.TranslateWorld(new Vector3(0f, 2f, 0f));
            Program.Check(retained.WorldPosition.Equals(new Vector3(3f, 2f, 0f)), "Movement helpers must preserve world position semantics and explicit distance units.");
            Program.Throws<ArgumentOutOfRangeException>(() => retained.MoveTowardsWorld(Vector3.ZERO, float.NaN));
        };
        world.Invoke(id, ScriptCallback.UPDATE);
        Program.Throws<InvalidOperationException>(() => { _ = retained!.WorldPosition; });
    }

    /// @brief Plain helper uses caller scope.
    static void PlainHelperUsesCallerScope()
    {
        using ManagedTestWorld world = new();
        ScriptCatalog catalog = world.Runtime.GetCatalog(1)!;
        Program.Check(catalog.Find("ManagedFixtures.PlainMovementHelper") is null,
            "An ordinary static helper must not become an attachable Script catalog entry.");
        ulong id = world.Create("ManagedFixtures.PlainHelperComponent");
        Program.Check(Program.CommitFields(world.Runtime, 1, id, "{\"target\":\"target-guid\"}").Success,
            "The caller must configure a target distinct from its own GameObject.");

        world.Invoke(id, ScriptCallback.UPDATE);
        Vector3 moved = new(1f, 0f, 0f);
        Program.Check(world.Bridge.Positions.GetValueOrDefault(202UL).Equals(moved) && world.Bridge.Position.Equals(Vector3.ZERO),
            "A normal helper called by Update must move the passed target, not the caller owner.");
        Program.Check(world.Bridge.LastGeneration == 1 && world.Bridge.LastOwner == 101 && world.Bridge.LastObject == 202,
            "The helper must use the existing caller generation and owner with a separate target identity.");
        Program.Check(ScriptApiRuntime.Current is null, "A normal helper must not retain the completed callback scope.");

        ScriptTypeDescriptor type = world.Type("ManagedFixtures.PlainHelperComponent");
        Type helper = type.Type.Assembly.GetType("ManagedFixtures.PlainMovementHelper", throwOnError: true)!;
        Action<GameObject, Vector3> move = helper.GetMethod("Move", BindingFlags.Public | BindingFlags.Static)!
            .CreateDelegate<Action<GameObject, Vector3>>();
        GameObject target = (GameObject)Program.Field(type, "target").Read(world.Instance(id))!;
        Program.Throws<InvalidOperationException>(() => move(target, new Vector3(5f, 0f, 0f)));
        Program.Check(world.Bridge.Positions.GetValueOrDefault(202UL).Equals(moved),
            "Calling the same helper after the callback must reject Engine access before changing the target.");
    }

    /// @brief Utility lookup retains generation identity.
    static void UtilityLookupRetainsGenerationIdentity()
    {
        string path = Path.Combine(AppContext.BaseDirectory, "Fixtures", "Dependency", "Fbzz.ManagedDependencyFixtures.dll");
        Program.RecordingBridge bridge = new();
        using ManagedScriptRuntime runtime = new(bridge);
        Type? oldBase = null;
        for (ulong generation = 1; generation <= 2; generation++)
        {
            Program.Check(runtime.LoadCandidate(path, generation, internalMode: true).Success, "A game dependency must load into the candidate collectible context.");
            ScriptTypeDescriptor health = runtime.GetCatalog(generation)!.Find("ManagedDependencyFixtures.DependencyHealthComponent")!;
            Type baseType = health.Type.BaseType!;
            Program.Check(baseType.Assembly != health.Type.Assembly, "The fixture must keep the requested base type in a separate utility DLL.");
            Program.Check(runtime.CreateInstance(generation, health.TypeName, 202, out ulong healthId).Success, "Derived fixture must construct.");
            Program.BindFixture(runtime, generation, healthId, 202, 202, "target-guid");
            Program.Check(runtime.CreateInstance(generation, "ManagedDependencyFixtures.DependencyCallerComponent", 101, out ulong callerId).Success, "The caller must construct.");
            Program.BindFixture(runtime, generation, callerId);
            bridge.Components[202] = [healthId];
            bridge.DuringTranslate = () =>
            {
                GameObject target = new(202, 1, "target-guid");
                MethodInfo lookup = typeof(GameObject).GetMethods().Single(method => method.Name == nameof(GameObject.GetComponents)
                    && method.IsGenericMethodDefinition && method.GetParameters().Length == 0).MakeGenericMethod(baseType);
                Array result = (Array)lookup.Invoke(target, null)!;
                Program.Check(result.Length == 1 && baseType.IsInstanceOfType(result.GetValue(0)), "An abstract Script from the same collectible dependency context must match its derived instance.");
                if (oldBase is not null)
                {
                    MethodInfo stale = typeof(GameObject).GetMethods().Single(method => method.Name == nameof(GameObject.GetComponents)
                        && method.IsGenericMethodDefinition && method.GetParameters().Length == 0).MakeGenericMethod(oldBase);
                    try { stale.Invoke(target, null); }
                    catch (TargetInvocationException exception) when (exception.InnerException is InvalidOperationException) { return; }
                    throw new InvalidOperationException("A same-name type retained from the old dependency context must be rejected.");
                }
            };
            ManagedRuntimeResult invoked = runtime.TryInvoke(generation, callerId, 101, 1, ScriptCallback.UPDATE);
            Program.Check(invoked.Success, invoked.Message);
            bridge.DuringTranslate = null;
            oldBase = baseType;
            Program.Check(runtime.RetireGeneration(generation).Success, "The fixture must retire its registered instances.");
        }
        GC.KeepAlive(oldBase);
    }
}
