/// @file    ManagedTestWorld.cs
/// @brief   実 Host の Script runtime と記録用 bridge を束ねる検証用の World。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using Fbzz;
using Fbzz.ManagedHost;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

namespace Fbzz.ManagedTests;

internal sealed class ManagedTestWorld : IDisposable
{
    internal ManagedTestWorld(Program.RecordingBridge? bridge = null)
    {
        Bridge = bridge ?? new();
        Runtime = new ManagedScriptRuntime(Bridge);
        ManagedRuntimeResult loaded = Runtime.LoadCandidate(Program.FixturePath("V1"), 1, internalMode: true);
        Program.Check(loaded.Success, loaded.Message);
    }
    internal Program.RecordingBridge Bridge { get; }
    internal ManagedScriptRuntime Runtime { get; }
    internal ScriptTypeDescriptor Type(string name) => Runtime.GetCatalog(1)!.Find(name)!;
    internal ulong Create(string name, ulong owner = 101, ulong objectId = 101, string guid = "owner-101")
    {
        Program.Check(Runtime.CreateInstance(1, name, owner, out ulong id).Success, "Fixture instance must construct.");
        Program.BindFixture(Runtime, 1, id, owner, objectId, guid);
        return id;
    }
    internal Script Instance(ulong id)
    {
        Program.Check(Runtime.TryInstance(1, id, out ManagedScriptRuntime.ScriptInstance? instance), "Fixture instance must remain registered.");
        return instance!.Instance;
    }
    internal void Invoke(ulong id, ScriptCallback callback)
    {
        ManagedRuntimeResult result = Runtime.TryInvoke(1, id, 101, 1, callback);
        Program.Check(result.Success, result.Message);
    }
    public void Dispose() { Runtime.Dispose(); }
}
