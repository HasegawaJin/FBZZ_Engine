/// @file    NativeDataAssetBridge.cs
/// @brief   native bridge の DataAsset stream 読み取りを bounded な連続 packet で実装する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.IO;
using System.Linq;
using System.Buffers;
using Fbzz;
using System.Collections.Generic;
using System.Text;
using System.Text.Json;
using System.Collections;
using System.Globalization;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;

namespace Fbzz.ManagedHost;

public static unsafe partial class EntryPoint
{
    sealed partial class NativeBridge : IScriptDataAssetNativeBridge
    {
        public Stream? OpenDataAssetStream(ScriptExecutionScope scope, string reference)
        {
            byte[] input = s_utf8.GetBytes(reference); BridgeReply opened = default;
            fixed (byte* bytes = input) {
                BridgeRequest request = Request(scope, 0, BridgeOp.READ_ASSET); request.Flags = 1; request.Input = bytes; request.InputBytes = (uint)input.Length;
                int status = m_dispatch(&request, &opened);
                if (status == (int)BridgeStatus.NOT_FOUND && opened.Status == BridgeStatus.NOT_FOUND) return null;
                RequireSuccess(status, opened.Status);
            }
            ulong token = unchecked((ulong)opened.Integer);
            if (token == 0 || opened.Generation > long.MaxValue) throw new InvalidDataException("Native asset snapshot identity/size is invalid.");
            ImmutableValueSnapshot.SnapshotStream? result = new(new SnapshotStorageBudget());
            byte[] packet = ArrayPool<byte>.Shared.Rent(65536);
            try {
                long offset = 0, total = (long)opened.Generation;
                while (offset < total) {
                    fixed (byte* output = packet) {
                        BridgeRequest request = Request(scope, token, BridgeOp.READ_ASSET); request.Flags = 2; request.Index = 65536;
                        request.Reserved0 = (uint)offset; request.Reserved1 = (uint)((ulong)offset >> 32); request.Output = output; request.OutputCapacity = 65536;
                        BridgeReply reply = default; int status = m_dispatch(&request, &reply); RequireSuccess(status, reply.Status);
                        if (reply.Generation != opened.Generation || reply.OutputBytes == 0 || reply.OutputBytes > 65536
                            || reply.Integer != offset + reply.OutputBytes || reply.Flags != (reply.Integer == total ? 1U : 0U))
                            throw new InvalidDataException("Native asset snapshot changed its bounded continuation contract.");
                        result.Write(packet.AsSpan(0, (int)reply.OutputBytes)); offset = reply.Integer;
                    }
                }
                result.Position = 0; Stream ready = result; result = null; return ready;
            } finally {
                result?.Dispose(); ArrayPool<byte>.Shared.Return(packet, clearArray: true);
                BridgeRequest close = Request(scope, token, BridgeOp.READ_ASSET); close.Flags = 3; BridgeReply reply = default; _ = m_dispatch(&close, &reply);
            }
        }
        public string? ReadDataAsset(ScriptExecutionScope scope, string reference)
        {
            using Stream? source = OpenDataAssetStream(scope, reference);
            if (source is null) return null;
            using StreamReader reader = new(source, s_utf8, detectEncodingFromByteOrderMarks: false); return reader.ReadToEnd();
        }
    }
}
