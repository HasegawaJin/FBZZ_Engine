/// @file    SplineFollower.cs
/// @brief   SplineFollower の型付き Component facade とラップモード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief 終点に着いたときの扱い。ONCE は 1 回で止まる、LOOP は始点へ戻る、PING_PONG は折り返す。
public enum SplineWrapMode { ONCE = 0, LOOP = 1, PING_PONG = 2 }

/// @brief GameObject をスプラインに沿って動かす SplineFollower の型付き facade。書き込みは Play 中のみ。
public sealed class SplineFollower : NativeComponent
{
    internal SplineFollower(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.SPLINE_FOLLOWER, lifetimeToken) { }
    /// @brief スプラインに沿った移動を進めるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(SplineFollowerSelector.GET_ENABLED).Flag; set => Invoke(SplineFollowerSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 移動中か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(SplineFollowerSelector.GET_IS_PLAYING).Flag;
    /// @brief 移動速度 [m/s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m/s")]
    public float Speed { get => Invoke(SplineFollowerSelector.GET_SPEED).Scalar; set => Invoke(SplineFollowerSelector.SET_SPEED, values: [value]); }
    /// @brief スプライン上の位置 (0 〜 1)。0 が始点、1 が終点。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "0_to_1")]
    public float NormalizedPosition { get => Invoke(SplineFollowerSelector.GET_NORMALIZED_POSITION).Scalar; set => Invoke(SplineFollowerSelector.SET_NORMALIZED_POSITION, values: [value]); }
    /// @brief 移動を始める。Play 中のみ。
    /// @param restart true なら Reverse に応じて 0 または 1 から始め直す。false なら現在の位置から続ける。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Restarts at zero or one according to Reverse, otherwise continues current progress.")]
    public void Play(bool restart = false) => Invoke(SplineFollowerSelector.PLAY, restart ? 1 : 0);
    /// @brief 移動を一時停止する。位置は保たれる。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Pause() => Invoke(SplineFollowerSelector.PAUSE);
    /// @brief 終点に着いたときの扱い。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public SplineWrapMode WrapMode { get => RuntimeComponentValue.ReadEnum<SplineWrapMode>(Invoke(SplineFollowerSelector.GET_WRAP_MODE)); set => Invoke(SplineFollowerSelector.SET_WRAP_MODE, RuntimeComponentValue.EnumValue(value)); }
    /// @brief スプラインの進行方向へ向きを合わせるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool OrientToPath { get => Invoke(SplineFollowerSelector.GET_ORIENT_TO_PATH).Flag; set => Invoke(SplineFollowerSelector.SET_ORIENT_TO_PATH, value ? 1 : 0); }
    /// @brief 終点から始点へ向かって進むか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Reverse { get => Invoke(SplineFollowerSelector.GET_REVERSE).Flag; set => Invoke(SplineFollowerSelector.SET_REVERSE, value ? 1 : 0); }
    /// @brief 追従しているスプラインを持つ GameObject。未設定なら null。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Lifetime = "exact_current_scene_entity")]
    public GameObject? SplineObject => Invoke(SplineFollowerSelector.GET_SPLINE_OBJECT).GameObject;
    /// @brief 現在のシーンにある Spline の GameObject を追従先にする。Play 中のみ。
    /// @param splineObject 追従先。null なら参照を解除する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Binds an existing native Spline row in the current Scene; null clears the reference.")]
    public void BindSpline(GameObject? splineObject) => Invoke(SplineFollowerSelector.BIND_SPLINE, related: splineObject);
}
