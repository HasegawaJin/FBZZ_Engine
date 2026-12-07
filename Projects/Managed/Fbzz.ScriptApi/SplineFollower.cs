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

public enum SplineWrapMode { ONCE = 0, LOOP = 1, PING_PONG = 2 }

public sealed class SplineFollower : NativeComponent
{
    internal SplineFollower(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.SPLINE_FOLLOWER, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(SplineFollowerSelector.GET_ENABLED).Flag; set => Invoke(SplineFollowerSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(SplineFollowerSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m/s")]
    public float Speed { get => Invoke(SplineFollowerSelector.GET_SPEED).Scalar; set => Invoke(SplineFollowerSelector.SET_SPEED, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "0_to_1")]
    public float NormalizedPosition { get => Invoke(SplineFollowerSelector.GET_NORMALIZED_POSITION).Scalar; set => Invoke(SplineFollowerSelector.SET_NORMALIZED_POSITION, values: [value]); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Restarts at zero or one according to Reverse, otherwise continues current progress.")]
    public void Play(bool restart = false) => Invoke(SplineFollowerSelector.PLAY, restart ? 1 : 0);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Pause() => Invoke(SplineFollowerSelector.PAUSE);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public SplineWrapMode WrapMode { get => RuntimeComponentValue.ReadEnum<SplineWrapMode>(Invoke(SplineFollowerSelector.GET_WRAP_MODE)); set => Invoke(SplineFollowerSelector.SET_WRAP_MODE, RuntimeComponentValue.EnumValue(value)); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool OrientToPath { get => Invoke(SplineFollowerSelector.GET_ORIENT_TO_PATH).Flag; set => Invoke(SplineFollowerSelector.SET_ORIENT_TO_PATH, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Reverse { get => Invoke(SplineFollowerSelector.GET_REVERSE).Flag; set => Invoke(SplineFollowerSelector.SET_REVERSE, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Lifetime = "exact_current_scene_entity")]
    public GameObject? SplineObject => Invoke(SplineFollowerSelector.GET_SPLINE_OBJECT).GameObject;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Binds an existing native Spline row in the current Scene; null clears the reference.")]
    public void BindSpline(GameObject? splineObject) => Invoke(SplineFollowerSelector.BIND_SPLINE, related: splineObject);
}
