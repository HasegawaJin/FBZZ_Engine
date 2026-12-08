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

/// @brief AudioSource の出力の一部を補助バスへ送る AudioMixerSend の型付き facade。
public sealed class AudioMixerSend : NativeComponent
{
    internal AudioMixerSend(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.AUDIO_MIXER_SEND, lifetimeToken) { }
    /// @brief 補助バスへの送りが有効か。書き込みは Play 中だけ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(AudioMixerSendSelector.GET_ENABLED).Flag; set => Invoke(AudioMixerSendSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 送り先の補助バスの名前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string Bus => Invoke(AudioMixerSendSelector.GET_BUS).String;
    /// @brief 補助バスへの送り量 (0 から 1)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "0_to_1")]
    public float Level => Invoke(AudioMixerSendSelector.GET_LEVEL).Scalar;
    /// @brief 送り先の補助バスと送り量をまとめて変更する。AudioSource 本体の音量は変わらない。Play 中だけ呼べる。
    /// @param bus 送り先の補助バスの名前。
    /// @param level 送り量 (0 から 1)。範囲外はエンジン側で丸められる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "level=0_to_1" }, Summary = "Changes the auxiliary bus and native clamped send level together; main source volume is unchanged.")]
    public void Set(string bus, float level) => Invoke(AudioMixerSendSelector.SET_SEND, values: [level], text: [bus]);
}
