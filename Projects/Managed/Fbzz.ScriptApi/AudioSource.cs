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

/// @brief 音を鳴らす AudioSource の型付き facade。
/// @note 再生・音量などの変更は、同じ GameObject の AudioSource が持つ設定を書き換える。
/// @note Play の同期 callback 内で既存 AudioSource サービスへ転送する。
public sealed partial class AudioSource : NativeComponent
{
    internal AudioSource(GameObject owner, ulong lifetimeToken = 0) : base(owner, 6, lifetimeToken) { }
    /// @brief Inspector で設定済みのクリップを先頭から再生する。
    public void Play() => Invoke(AudioSelector.PLAY);
    /// @brief 再生を止める。
    public void Stop() => Invoke(AudioSelector.STOP);
    /// @brief 再生位置を保ったまま一時停止する。Resume で続きから鳴る。
    public void Pause() => Invoke(AudioSelector.PAUSE);
    /// @brief Pause した音を続きから再開する。停止中・未再生なら何もしない。
    public void Resume() => Invoke(AudioSelector.RESUME);
    /// @brief 再生中か。Pause 中は false になるので、一時停止の判定は IsPaused を使う。
    [ApiContract(Call = "read")]
    public bool IsPlaying() => Invoke(AudioSelector.IS_PLAYING).Flag;
    /// @brief 音量 (0 から 1) を返す。AudioSource が無ければ 0。
    [ApiContract(Call = "read")]
    public float GetVolume() => Invoke(AudioSelector.GET_VOLUME).Scalar;
    /// @brief ピッチの倍率を返す。AudioSource が無ければ 1。
    [ApiContract(Call = "read")]
    public float GetPitch() => Invoke(AudioSelector.GET_PITCH).Scalar;
    /// @brief ループ再生が有効か。
    [ApiContract(Call = "read")]
    public bool GetLoop() => Invoke(AudioSelector.GET_LOOP).Flag;
    /// @brief Pause で一時停止中か。
    [ApiContract(Call = "read")]
    public bool IsPaused() => Invoke(AudioSelector.IS_PAUSED).Flag;
    /// @brief 2D と 3D の混ぜ具合 (0 で 2D、1 で完全な 3D) を返す。
    [ApiContract(Call = "read")]
    public float GetSpatialBlend() => Invoke(AudioSelector.GET_SPATIAL_BLEND).Scalar;
    /// @brief 出力先ミキサーバスの名前を返す。
    [ApiContract(Call = "read")]
    public string GetBus() => Invoke(AudioSelector.GET_BUS).String;
    /// @brief 指定したクリップを先頭から再生する。
    /// @param clipPath 再生するクリップのアセットパス。
    public void Play(string clipPath) => Invoke(AudioSelector.PLAY_PATH, text: [clipPath]);
    /// @brief 音量を設定する。
    /// @param volume 音量。0 から 1 に丸められる。
    public void SetVolume(float volume) => Invoke(AudioSelector.SET_VOLUME, values: [volume]);
    /// @brief ループ再生の有効・無効を設定する。
    /// @param loop true でループする。
    public void SetLoop(bool loop) => Invoke(AudioSelector.SET_LOOP, loop ? 1 : 0);
    /// @brief ピッチの倍率を設定する。
    /// @param pitch ピッチの倍率。0.01 から 4 に丸められる。
    public void SetPitch(float pitch) => Invoke(AudioSelector.SET_PITCH, values: [pitch]);
    /// @brief 2D と 3D の混ぜ具合を設定する。
    /// @param blend 0 で 2D、1 で完全な 3D。0 から 1 に丸められる。
    public void SetSpatialBlend(float blend) => Invoke(AudioSelector.SET_SPATIAL_BLEND, values: [blend]);
    /// @brief 3D 音の距離減衰の範囲を設定する。
    /// @param minDistance 減衰が始まる距離 [m]。負値は 0 に丸められる。
    /// @param maxDistance 減衰を評価する最遠距離 [m]。minDistance + 0.001 未満にはならない。
    /// @param rolloff 減衰の強さの倍率。0.01 未満は 0.01 に丸められる。
    public void Set3DDistances(float minDistance, float maxDistance, float rolloff = 1f) => Invoke(AudioSelector.SET_3D_DISTANCES, values: [minDistance, maxDistance, rolloff]);
    /// @brief 主の再生を止めずに、クリップを 1 回だけ重ねて鳴らす。同じフレームに何度呼んでもすべて鳴る。
    /// @param clipPath 再生するクリップのアセットパス。空文字なら何もしない。
    /// @param volumeScale AudioSource の音量に掛ける倍率。負値は 0 に丸められる。
    public void PlayOneShot(string clipPath, float volumeScale = 1f) => Invoke(AudioSelector.PLAY_ONE_SHOT, values: [volumeScale], text: [clipPath]);
    /// @brief 主の再生の音量を、現在の値から指定の倍率へ時間をかけて変える。AudioSource の音量とは別枠で掛かる。再生していなければ何もしない。
    /// @param gain 目標の倍率。
    /// @param seconds フェードにかける時間 [s]。負値は 0 に丸められる。
    public void FadeTo(float gain, float seconds) => Invoke(AudioSelector.FADE_TO, values: [gain, seconds]);
    /// @brief フェードアウトし切ったところで停止する。呼んだ時点で IsPlaying は false になる。再生していなければ何もしない。
    /// @param seconds フェードアウトにかける時間 [s]。負値は 0 に丸められる。
    public void FadeOutAndStop(float seconds) => Invoke(AudioSelector.FADE_OUT_AND_STOP, values: [seconds]);
    /// @brief 出力先のミキサーバスを変更する。
    /// @param bus バスの名前。Project Settings の Audio で定義した名前で、未知の名前は Master へ落ちる。
    public void SetBus(string bus) => Invoke(AudioSelector.SET_BUS, text: [bus]);
    /// @brief 生成済みの合成クリップを、この GameObject の AudioSource で鳴らす (3D 減衰・遮蔽が効く)。
    /// @param clip ScriptAudio で合成したクリップのハンドル。
    public void PlayClip(SynthClip clip) => Invoke(AudioSelector.PLAY_CLIP, clip.Handle);
    /// @brief 生成済みの合成クリップを主の再生として鳴らす。AudioSource のループ設定に従う。
    /// @param clip ScriptAudio で合成したクリップのハンドル。
    public void PlayClipAsSource(SynthClip clip) => Invoke(AudioSelector.PLAY_CLIP_AS_SOURCE, clip.Handle);
    /// @brief 合成パラメーターから音を作り、その場で 1 回だけ鳴らす。使い捨ての音向け。繰り返し鳴らす音は ScriptAudio で合成したクリップを使い回す。
    /// @param spec 合成パラメーター。
    public void PlaySynth(SynthSpec spec) => Invoke(AudioSelector.PLAY_SYNTH_SPEC, spec.Packed, values: spec.Values);
    /// @brief プリセットから音を作り、その場で 1 回だけ鳴らす。
    /// @param preset 合成プリセット。定義外の値は例外になる。
    /// @param seed 0 以外ならプリセットの派生を作る乱数の種。
    public void PlaySynth(SynthPreset preset, uint seed = 0)
    { ScriptAudio.CheckPreset(preset); Invoke(AudioSelector.PLAY_SYNTH_PRESET, ScriptAudio.Pack(preset, seed)); }
}
