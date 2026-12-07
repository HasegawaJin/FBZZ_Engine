/// @file    AudioMixerSend.cs
/// @brief   AudioMixerSend の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

public sealed class AudioMixerSend : NativeComponent
{
    internal AudioMixerSend(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.AUDIO_MIXER_SEND, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(AudioMixerSendSelector.GET_ENABLED).Flag; set => Invoke(AudioMixerSendSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string Bus => Invoke(AudioMixerSendSelector.GET_BUS).String;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "0_to_1")]
    public float Level => Invoke(AudioMixerSendSelector.GET_LEVEL).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "level=0_to_1" }, Summary = "Changes the auxiliary bus and native clamped send level together; main source volume is unchanged.")]
    public void Set(string bus, float level) => Invoke(AudioMixerSendSelector.SET_SEND, values: [level], text: [bus]);
}
