/// @file    SynthSpec.cs
/// @brief   効果音の合成パラメーター、波形、プリセット。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

public enum SynthWave : uint { SINE = 0, SQUARE = 1, SAW = 2, TRIANGLE = 3, NOISE = 4 }

public enum SynthPreset : uint { PICKUP = 0, LASER = 1, EXPLOSION = 2, POWER_UP = 3, HIT = 4, JUMP = 5, BLIP = 6 }

/// @note 純粋な効果音パラメーター。秒・Hz・波形値域は既存自作 Synth と同じ。保存 codec は対象外。
public struct SynthSpec
{
    public SynthSpec() { Wave = SynthWave.SQUARE; Attack = 0f; Sustain = 0.1f; Decay = 0.2f; Punch = 0f; StartFrequency = 440f; MinFrequency = 0f; Slide = 0f; VibratoDepth = 0f; VibratoRate = 0f; DutyCycle = 0.5f; DutySweep = 0f; LowPassCutoff = 1f; LowPassSweep = 0f; HighPassCutoff = 0f; BitCrush = 0f; RepeatRate = 0f; ArpeggioMod = 0f; Amplitude = 0.5f; Seed = 0; SampleRate = 0; }
    public SynthWave Wave;
    public float Attack;
    public float Sustain;
    public float Decay;
    public float Punch;
    public float StartFrequency;
    public float MinFrequency;
    public float Slide;
    public float VibratoDepth;
    public float VibratoRate;
    public float DutyCycle;
    public float DutySweep;
    public float LowPassCutoff;
    public float LowPassSweep;
    public float HighPassCutoff;
    public float BitCrush;
    public float RepeatRate;
    public float ArpeggioMod;
    public float Amplitude;
    public uint Seed;
    public uint SampleRate;
    internal long Packed => unchecked((long)(((ulong)SampleRate << 32) | Seed));
    internal float[] Values => [(float)Wave, Attack, Sustain, Decay, Punch, StartFrequency, MinFrequency, Slide, VibratoDepth, VibratoRate, DutyCycle, DutySweep, LowPassCutoff, LowPassSweep, HighPassCutoff, BitCrush, RepeatRate, ArpeggioMod, Amplitude];
    internal static SynthSpec From(NativeServiceResult result)
    {
        if (result.ValueCount != 19 || result.Value(0) < 0f || result.Value(0) > 4f || MathF.Truncate(result.Value(0)) != result.Value(0))
            throw new InvalidOperationException("Invalid SynthSpec response.");
        ulong packed = unchecked((ulong)result.Integer);
        return new() { Wave = (SynthWave)result.Value(0), Attack = result.Value(1), Sustain = result.Value(2), Decay = result.Value(3), Punch = result.Value(4), StartFrequency = result.Value(5), MinFrequency = result.Value(6), Slide = result.Value(7), VibratoDepth = result.Value(8), VibratoRate = result.Value(9), DutyCycle = result.Value(10), DutySweep = result.Value(11), LowPassCutoff = result.Value(12), LowPassSweep = result.Value(13), HighPassCutoff = result.Value(14), BitCrush = result.Value(15), RepeatRate = result.Value(16), ArpeggioMod = result.Value(17), Amplitude = result.Value(18), Seed = (uint)packed, SampleRate = (uint)(packed >> 32) };
    }
}
