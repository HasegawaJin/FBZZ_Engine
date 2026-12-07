/// @file    AudioLoop.cs
/// @brief   Script 専用の独立ループと、その設定値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @note 所属 Script 専用の独立ループ。無効化・破棄・リロードで失効する。保存はしない。
public sealed class AudioLoop
{
    internal long Handle;
    internal ScriptAudio? Owner;
    public bool IsValid => Owner is not null && Owner.LoopIsValid(this);
}

public readonly struct AudioLoopSettings
{
    public AudioLoopSettings(string label = "Loop", string bus = "SE", float spatialBlend = 1f, float minDistance = 2f, float maxDistance = 22f)
    { Label = label; Bus = bus; SpatialBlend = spatialBlend; MinDistance = minDistance; MaxDistance = maxDistance; m_initialized = true; }
    readonly bool m_initialized;
    public string Label { get; }
    public string Bus { get; }
    public float SpatialBlend { get; }
    public float MinDistance { get; }
    public float MaxDistance { get; }
    internal AudioLoopSettings Effective => m_initialized ? this : new("Loop", "SE", 1f, 2f, 22f);
}
