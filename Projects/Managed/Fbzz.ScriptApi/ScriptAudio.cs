/// @file    ScriptAudio.cs
/// @brief   2D 音・合成音資源・所有 loop を扱う GameObject サービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note 2D 音・合成音資源・所有 loop を扱う GameObject サービス。主 AudioSource Component を要求しない。
public sealed class ScriptAudio
{
    internal ScriptAudio(GameObject owner) { m_owner = owner; }
    readonly GameObject m_owner;
    NativeServiceResult Invoke(AudioSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
        => OwnerServiceCall.Invoke(m_owner, selector, integer, values, text);
    [ApiContract(Call = "read")]
    public bool IsBGMPlaying() => Invoke(AudioSelector.IS_BGM_PLAYING).Flag;
    public bool Preload(string clipPath) => Invoke(AudioSelector.PRELOAD, text: [clipPath]).Flag;
    public void PlayAtPoint(string clipPath, Vector3 position, float volume = 1f) => Invoke(AudioSelector.PLAY_AT_POINT, values: [position.X, position.Y, position.Z, volume], text: [clipPath]);
    public void PlayBGM(string clipPath, bool loop = true, float fadeSeconds = 0f) => Invoke(AudioSelector.PLAY_BGM, loop ? 1 : 0, values: [fadeSeconds], text: [clipPath]);
    public void StopBGM(float fadeSeconds = 0f) => Invoke(AudioSelector.STOP_BGM, values: [fadeSeconds]);
    public void SetBusVolume(string bus, float volume) => Invoke(AudioSelector.SET_BUS_VOLUME, values: [volume], text: [bus]);
    [ApiContract(Call = "read")]
    public float GetBusVolume(string bus) => Invoke(AudioSelector.GET_BUS_VOLUME, text: [bus]).Scalar;
    public void SetBusLowPass(string bus, float normalizedCutoff) => Invoke(AudioSelector.SET_BUS_LOW_PASS, values: [normalizedCutoff], text: [bus]);
    public SynthSpec MakeSpec(SynthPreset preset, uint seed = 0)
    { CheckPreset(preset); return SynthSpec.From(Invoke(AudioSelector.MAKE_SPEC, Pack(preset, seed))); }
    public SynthSpec MutateSpec(SynthSpec spec, float amount, uint seed)
    {
        if (!float.IsFinite(amount) || amount < 0f || amount > 1f) throw new ArgumentOutOfRangeException(nameof(amount));
        float[] values = new float[20]; spec.Values.CopyTo(values, 0); values[19] = amount;
        return SynthSpec.From(Invoke(AudioSelector.MUTATE_SPEC, spec.Packed, values: values, text: [seed.ToString(System.Globalization.CultureInfo.InvariantCulture)]));
    }
    public bool LoadSpec(string path, out SynthSpec spec)
    {
        NativeServiceResult result = Invoke(AudioSelector.LOAD_SPEC, text: [path]);
        if (result.ValueCount == 0) { spec = default; return false; }
        spec = SynthSpec.From(result); return true;
    }
    public SynthClip Synthesize(SynthSpec spec) => new(Invoke(AudioSelector.SYNTHESIZE_SPEC, spec.Packed, values: spec.Values).Integer);
    public SynthClip Synthesize(SynthPreset preset, uint seed = 0)
    { CheckPreset(preset); return new(Invoke(AudioSelector.SYNTHESIZE_PRESET, Pack(preset, seed)).Integer); }
    public void ReleaseClip(SynthClip clip) => Invoke(AudioSelector.RELEASE_CLIP, clip.Handle);
    public void PlaySynth2D(SynthSpec spec, string bus = "UI") => Invoke(AudioSelector.PLAY_SYNTH_2D, spec.Packed, values: spec.Values, text: [bus]);
    public void PlayClip2D(SynthClip clip, string bus = "UI") => Invoke(AudioSelector.PLAY_CLIP_2D, clip.Handle, text: [bus]);
    public void PlayClipAtPoint(SynthClip clip, Vector3 position, float volume = 1f) => Invoke(AudioSelector.PLAY_CLIP_AT_POINT, clip.Handle, values: [position.X, position.Y, position.Z, volume]);
    public bool UpdateLoop(AudioLoop loop, string path, float volume, float pitch = 1f, AudioLoopSettings settings = default)
    {
        ArgumentNullException.ThrowIfNull(loop);
        AudioLoopSettings effective = settings.Effective;
        NativeServiceResult result = Invoke(AudioSelector.UPDATE_LOOP, loop.Handle, values: [volume, pitch, effective.SpatialBlend, effective.MinDistance, effective.MaxDistance], text: [path, effective.Label, effective.Bus]);
        if (!result.Flag) return false;
        if (result.ValueCount != 0 || result.Text.Length != 1 || !long.TryParse(result.Text[0], System.Globalization.NumberStyles.None,
            System.Globalization.CultureInfo.InvariantCulture, out long handle)) throw new InvalidOperationException("Invalid AudioLoop response.");
        loop.Handle = handle; loop.Owner = this; return true;
    }
    public bool StopLoop(AudioLoop loop) { ArgumentNullException.ThrowIfNull(loop); return Invoke(AudioSelector.STOP_LOOP, loop.Handle).Flag; }
    public void ReleaseLoop(AudioLoop loop)
    { ArgumentNullException.ThrowIfNull(loop); Invoke(AudioSelector.RELEASE_LOOP, loop.Handle); loop.Handle = 0; loop.Owner = null; }
    internal bool LoopIsValid(AudioLoop loop) => Invoke(AudioSelector.IS_LOOP_VALID, loop.Handle).Flag;
    internal static long Pack(SynthPreset preset, uint seed) => unchecked((long)(((ulong)preset << 32) | seed));
    internal static void CheckPreset(SynthPreset preset) { if ((uint)preset > 6) throw new ArgumentOutOfRangeException(nameof(preset)); }
}
