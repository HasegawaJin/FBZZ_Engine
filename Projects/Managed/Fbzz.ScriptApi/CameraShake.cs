/// @file    CameraShake.cs
/// @brief   CameraShake の型付き Component facade と設定値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @brief CameraShake の揺れの形を決める設定の読み取り用の値。
public readonly struct CameraShakeSettings
{
    internal CameraShakeSettings(NativeServiceResult result)
    {
        if (result.ValueCount != 5) throw new InvalidOperationException("Invalid native CameraShake settings response.");
        Amplitude = result.Value(0); RotationAmplitudeDegrees = result.Value(1); Frequency = result.Value(2); Duration = result.Value(3); FalloffPower = result.Value(4);
    }
    /// @brief 位置の最大振れ幅 [m]。
    public float Amplitude { get; }
    /// @brief 回転の最大振れ幅 [度]。
    public float RotationAmplitudeDegrees { get; }
    /// @brief ノイズの変化速度 [Hz 相当]。
    public float Frequency { get; }
    /// @brief 揺れが 0 まで弱まる時間 [s]。
    public float Duration { get; }
    /// @brief 減衰の指数。(1 - 進行度) をこの値で累乗して強さにするので、大きいほど早く弱まる。
    public float FalloffPower { get; }
}

/// @brief ノイズでカメラの位置と回転をずらし、時間とともに弱める CameraShake の型付き facade。
public sealed class CameraShake : NativeComponent
{
    internal CameraShake(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.CAMERA_SHAKE, lifetimeToken) { }
    /// @brief false なら揺れず、適用済みのずれも戻す。書き込みは Play 中だけ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(CameraShakeSelector.GET_ENABLED).Flag; set => Invoke(CameraShakeSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 揺れの再生中か。Duration に達すると false に戻る。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(CameraShakeSelector.GET_IS_PLAYING).Flag;
    /// @brief 再生開始からの経過時間 [s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float Elapsed => Invoke(CameraShakeSelector.GET_ELAPSED).Scalar;
    /// @brief 揺れを経過時間 0 から再生し直す。Play 中だけ呼べる。同じ種なら同じ揺れになる。
    /// @param amplitude 位置の最大振れ幅 [m]。負値は 0 に丸められる。
    /// @param duration 揺れが 0 まで弱まる時間 [s]。負値は 0 に丸められる。
    /// @param seed ノイズの種。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "amplitude=m", "duration=s" }, Summary = "Starts native deterministic shake, resetting elapsed; negative amplitude and duration clamp to zero.")]
    public void Play(float amplitude, float duration, int seed = 1) => Invoke(CameraShakeSelector.PLAY, seed, [amplitude, duration]);
    /// @brief 再生を止める。適用済みのずれは CameraRigSystem が次の更新で戻す。Play 中だけ呼べる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Stops playback; CameraRigSystem restores the previously applied offset on its next update.")]
    public void Stop() => Invoke(CameraShakeSelector.STOP);
    /// @brief 揺れの回転量・速さ・減衰を設定する。Play 中だけ呼べる。
    /// @param rotationAmplitudeDegrees 回転の最大振れ幅 [度]。
    /// @param frequency ノイズの変化速度 [Hz 相当]。
    /// @param falloffPower 減衰の指数 (無次元)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "rotationAmplitudeDegrees=degree", "frequency=1/s", "falloffPower=dimensionless" })]
    public void Configure(float rotationAmplitudeDegrees, float frequency, float falloffPower) => Invoke(CameraShakeSelector.CONFIGURE, values: [rotationAmplitudeDegrees, frequency, falloffPower]);
    /// @brief 現在の揺れの設定 (位置・回転の振れ幅、速さ、時間、減衰) をまとめて返す。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public CameraShakeSettings Settings => new(Invoke(CameraShakeSelector.GET_SETTINGS));
    /// @brief ノイズの種。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int Seed => Invoke(CameraShakeSelector.GET_SEED).Int32;
}
