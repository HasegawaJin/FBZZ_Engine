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

/// @brief 基本波形。NOISE のときは StartFrequency がノイズの粗さになる。
public enum SynthWave : uint { SINE = 0, SQUARE = 1, SAW = 2, TRIANGLE = 3, NOISE = 4 }

/// @brief sfxr 由来の定番プリセット。
public enum SynthPreset : uint { PICKUP = 0, LASER = 1, EXPLOSION = 2, POWER_UP = 3, HIT = 4, JUMP = 5, BLIP = 6 }

/// @note 純粋な効果音パラメーター。秒・Hz・波形値域は既存自作 Synth と同じ。保存 codec は対象外。
public struct SynthSpec
{
    /// @brief 既定値 (矩形波、440 Hz、sustain 0.1 s、decay 0.2 s、amplitude 0.5) で作る。
    public SynthSpec() { Wave = SynthWave.SQUARE; Attack = 0f; Sustain = 0.1f; Decay = 0.2f; Punch = 0f; StartFrequency = 440f; MinFrequency = 0f; Slide = 0f; VibratoDepth = 0f; VibratoRate = 0f; DutyCycle = 0.5f; DutySweep = 0f; LowPassCutoff = 1f; LowPassSweep = 0f; HighPassCutoff = 0f; BitCrush = 0f; RepeatRate = 0f; ArpeggioMod = 0f; Amplitude = 0.5f; Seed = 0; SampleRate = 0; }
    /// @brief 波形の種類。
    public SynthWave Wave;
    /// @brief 立ち上がりの時間 [s]。総再生長は Attack + Sustain + Decay。
    public float Attack;
    /// @brief 音量を保つ時間 [s]。
    public float Sustain;
    /// @brief 減衰にかかる時間 [s]。
    public float Decay;
    /// @brief Sustain の開始直後の音量ブースト率 (0 〜 1)。Sustain の終わりで 1 倍に戻る。
    public float Punch;
    /// @brief 開始周波数 [Hz]。NOISE ではノイズの粗さ。
    public float StartFrequency;
    /// @brief スライドの下限周波数 [Hz]。0 で下限なし。
    public float MinFrequency;
    /// @brief 1 秒あたりのオクターブ変化。負で下降。
    public float Slide;
    /// @brief ビブラートの周波数に対する揺れ幅 (0 〜 1)。
    public float VibratoDepth;
    /// @brief ビブラートの速さ [Hz]。
    public float VibratoRate;
    /// @brief 矩形波のデューティ比 (0 〜 1)。SQUARE のみ有効。
    public float DutyCycle;
    /// @brief 1 秒あたりのデューティ比の変化。
    public float DutySweep;
    /// @brief 低域通過の正規化カットオフ (0 〜 1)。1 で無加工。
    public float LowPassCutoff;
    /// @brief 1 秒あたりの LowPassCutoff の変化。
    public float LowPassSweep;
    /// @brief 高域通過の正規化カットオフ (0 〜 1)。0 で無加工。
    public float HighPassCutoff;
    /// @brief 量子化の粗さ。0 で無加工、1 に近いほど粗い。
    public float BitCrush;
    /// @brief 発振器を作り直す頻度 [Hz]。0 で反復なし。
    public float RepeatRate;
    /// @brief 反復ごとに基準周波数へ掛ける倍率。0 または 1 で変化なし。
    public float ArpeggioMod;
    /// @brief 出力の振幅。
    public float Amplitude;
    /// @brief ノイズの再現性を決めるシード。0 でも決定論的 (既定のシードを使う)。
    public uint Seed;
    /// @brief サンプリング周波数 [Hz]。0 なら 44100。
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
