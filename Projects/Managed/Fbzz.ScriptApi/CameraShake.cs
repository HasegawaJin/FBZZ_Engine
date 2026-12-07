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

public readonly struct CameraShakeSettings
{
    internal CameraShakeSettings(NativeServiceResult result)
    {
        if (result.ValueCount != 5) throw new InvalidOperationException("Invalid native CameraShake settings response.");
        Amplitude = result.Value(0); RotationAmplitudeDegrees = result.Value(1); Frequency = result.Value(2); Duration = result.Value(3); FalloffPower = result.Value(4);
    }
    public float Amplitude { get; }
    public float RotationAmplitudeDegrees { get; }
    public float Frequency { get; }
    public float Duration { get; }
    public float FalloffPower { get; }
}

public sealed class CameraShake : NativeComponent
{
    internal CameraShake(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.CAMERA_SHAKE, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(CameraShakeSelector.GET_ENABLED).Flag; set => Invoke(CameraShakeSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(CameraShakeSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float Elapsed => Invoke(CameraShakeSelector.GET_ELAPSED).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "amplitude=m", "duration=s" }, Summary = "Starts native deterministic shake, resetting elapsed; negative amplitude and duration clamp to zero.")]
    public void Play(float amplitude, float duration, int seed = 1) => Invoke(CameraShakeSelector.PLAY, seed, [amplitude, duration]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Stops playback; CameraRigSystem restores the previously applied offset on its next update.")]
    public void Stop() => Invoke(CameraShakeSelector.STOP);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "rotationAmplitudeDegrees=degree", "frequency=1/s", "falloffPower=dimensionless" })]
    public void Configure(float rotationAmplitudeDegrees, float frequency, float falloffPower) => Invoke(CameraShakeSelector.CONFIGURE, values: [rotationAmplitudeDegrees, frequency, falloffPower]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public CameraShakeSettings Settings => new(Invoke(CameraShakeSelector.GET_SETTINGS));
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int Seed => Invoke(CameraShakeSelector.GET_SEED).Int32;
}
