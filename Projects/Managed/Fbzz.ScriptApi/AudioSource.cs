/// @file    AudioSource.cs
/// @brief   AudioSource サービスへ転送する型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note Play の同期 callback 内で既存 AudioSource サービスへ転送する。
public sealed partial class AudioSource : NativeComponent
{
    internal AudioSource(GameObject owner, ulong lifetimeToken = 0) : base(owner, 6, lifetimeToken) { }
    public void Play() => Invoke(AudioSelector.PLAY);
    public void Stop() => Invoke(AudioSelector.STOP);
    public void Pause() => Invoke(AudioSelector.PAUSE);
    public void Resume() => Invoke(AudioSelector.RESUME);
    [ApiContract(Call = "read")]
    public bool IsPlaying() => Invoke(AudioSelector.IS_PLAYING).Flag;
    [ApiContract(Call = "read")]
    public float GetVolume() => Invoke(AudioSelector.GET_VOLUME).Scalar;
    [ApiContract(Call = "read")]
    public float GetPitch() => Invoke(AudioSelector.GET_PITCH).Scalar;
    [ApiContract(Call = "read")]
    public bool GetLoop() => Invoke(AudioSelector.GET_LOOP).Flag;
    [ApiContract(Call = "read")]
    public bool IsPaused() => Invoke(AudioSelector.IS_PAUSED).Flag;
    [ApiContract(Call = "read")]
    public float GetSpatialBlend() => Invoke(AudioSelector.GET_SPATIAL_BLEND).Scalar;
    [ApiContract(Call = "read")]
    public string GetBus() => Invoke(AudioSelector.GET_BUS).String;
    public void Play(string clipPath) => Invoke(AudioSelector.PLAY_PATH, text: [clipPath]);
    public void SetVolume(float volume) => Invoke(AudioSelector.SET_VOLUME, values: [volume]);
    public void SetLoop(bool loop) => Invoke(AudioSelector.SET_LOOP, loop ? 1 : 0);
    public void SetPitch(float pitch) => Invoke(AudioSelector.SET_PITCH, values: [pitch]);
    public void SetSpatialBlend(float blend) => Invoke(AudioSelector.SET_SPATIAL_BLEND, values: [blend]);
    public void Set3DDistances(float minDistance, float maxDistance, float rolloff = 1f) => Invoke(AudioSelector.SET_3D_DISTANCES, values: [minDistance, maxDistance, rolloff]);
    public void PlayOneShot(string clipPath, float volumeScale = 1f) => Invoke(AudioSelector.PLAY_ONE_SHOT, values: [volumeScale], text: [clipPath]);
    public void FadeTo(float gain, float seconds) => Invoke(AudioSelector.FADE_TO, values: [gain, seconds]);
    public void FadeOutAndStop(float seconds) => Invoke(AudioSelector.FADE_OUT_AND_STOP, values: [seconds]);
    public void SetBus(string bus) => Invoke(AudioSelector.SET_BUS, text: [bus]);
    public void PlayClip(SynthClip clip) => Invoke(AudioSelector.PLAY_CLIP, clip.Handle);
    public void PlayClipAsSource(SynthClip clip) => Invoke(AudioSelector.PLAY_CLIP_AS_SOURCE, clip.Handle);
    public void PlaySynth(SynthSpec spec) => Invoke(AudioSelector.PLAY_SYNTH_SPEC, spec.Packed, values: spec.Values);
    public void PlaySynth(SynthPreset preset, uint seed = 0)
    { ScriptAudio.CheckPreset(preset); Invoke(AudioSelector.PLAY_SYNTH_PRESET, ScriptAudio.Pack(preset, seed)); }
}
