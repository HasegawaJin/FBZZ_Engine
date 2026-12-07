/// @file    ManagedScriptRuntime.SettingsLivePages.cs
/// @brief   Direct bounded settings pages read only visible values without capturing, hashing or copying their full parent arrays.
/// @author  Hasegawa Jin
/// @date    2026-10-05
using System;
using System.Collections;
using System.Linq;
using System.Text.Json;
using Fbzz;
using System.Collections.Generic;
using System.IO;
using System.Buffers;
using System.Text;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

public sealed partial class ManagedScriptRuntime
{
    public ManagedRuntimeResult ReadSettingsPage(ulong generation, ulong instanceId, string request, out string page)
    {
        page = "";
        if (!IsPreparationThread()) return new(BridgeStatus.INVALID_SCOPE);
        if (!TryInstance(generation, instanceId, out ScriptInstance? record)) return new(BridgeStatus.STALE_GENERATION);
        try {
            using JsonDocument document = JsonDocument.Parse(request); JsonElement input = document.RootElement;
            Keys(input, "path", "start", "count", "packetBytes");
            string path = input.GetProperty("path").GetString() ?? "";
            long start = input.TryGetProperty("start", out JsonElement startValue) ? startValue.GetInt64() : 0;
            int count = input.TryGetProperty("count", out JsonElement countValue) ? countValue.GetInt32() : 64;
            int packetBytes = input.TryGetProperty("packetBytes", out JsonElement capacity) ? capacity.GetInt32() : 65536;
            page = SettingsLivePages.Read(record, path, start, count, packetBytes);
            return new(BridgeStatus.OK);
        } catch (Exception exception) { return new(BridgeStatus.INVALID_ARGUMENT, Describe(exception)); }
    }
}
