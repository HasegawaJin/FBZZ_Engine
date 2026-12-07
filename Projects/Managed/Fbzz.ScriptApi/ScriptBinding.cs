/// @file    ScriptBinding.cs
/// @brief   Script 実体と native 側の束縛を表す内部型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

internal sealed class ScriptBinding
{
    internal ScriptBinding(ulong generation, ulong instanceId, ulong ownerId, string savedScriptId = "", string typeKey = "")
    {
        Generation = generation; InstanceId = instanceId; OwnerId = ownerId; SavedScriptId = savedScriptId; TypeKey = typeKey;
        GameObject = new GameObject(0, 0, ""); Time = new ScriptTime(this); Input = new ScriptInput(this); Scene = new ScriptScene(this); Objects = new ScriptObjects(this); Physics = new ScriptPhysics(this);
        Jobs = new ScriptJobs(this); Events = new ScriptEvents(this); DataAssets = new ScriptDataAssets(this);
        App = new ScriptApplication(this); Cursor = new ScriptCursor(this);
        Save = new ScriptSave(this); Config = new ScriptConfig(this);
        Render = new ScriptRender(this); Display = new ScriptDisplay(this);
        Assets = new ScriptAssets(this);
    }
    internal ulong Generation { get; }
    internal ulong InstanceId { get; }
    internal ulong OwnerId { get; }
    internal string SavedScriptId { get; }
    internal string TypeKey { get; }
    internal string ScriptBirth { get; set; } = "";
    internal bool Active { get; set; } = true;
    internal GameObject GameObject { get; set; }
    internal ScriptTime Time { get; }
    internal ScriptInput Input { get; }
    internal ScriptScene Scene { get; }
    internal ScriptRender Render { get; }
    internal ScriptDisplay Display { get; }
    internal ScriptAssets Assets { get; }
    internal ScriptObjects Objects { get; }
    internal ScriptPhysics Physics { get; }
    internal ScriptApplication App { get; }
    internal ScriptCursor Cursor { get; }
    internal ScriptSave Save { get; }
    internal ScriptConfig Config { get; }
    internal ScriptJobs Jobs { get; }
    internal ScriptEvents Events { get; }
    internal ScriptDataAssets DataAssets { get; }
}
