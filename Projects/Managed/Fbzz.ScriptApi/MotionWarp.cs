/// @file    MotionWarp.cs
/// @brief   MotionWarp の型付き Component facade と点モード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public enum MotionWarpPointMode { CAPTURED = 0, LIVE = 1 }

public sealed class MotionWarp : NativeComponent
{
    internal MotionWarp(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.MOTION_WARP, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(MotionWarpSelector.GET_ENABLED).Flag; set => Invoke(MotionWarpSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsWarping => Invoke(MotionWarpSelector.GET_IS_WARPING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float RemainingTime => Invoke(MotionWarpSelector.GET_REMAINING_TIME).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float RemainingDistance => Invoke(MotionWarpSelector.GET_REMAINING_DISTANCE).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "duration=s" }, ParameterCoordinates = new[] { "position=world" }, Failure = "nonpositive_duration_or_nonfinite_input_throws; expired_row_or_scope_throws")]
    public void WarpTo(Vector3 position, float duration) => Invoke(MotionWarpSelector.WARP_TO, values: [position.X, position.Y, position.Z, duration]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "duration=s" }, ParameterCoordinates = new[] { "position=world", "rotation=world" }, Summary = "Starts position and rotation correction using a finite nondegenerate normalized pose.")]
    public void WarpToPose(Vector3 position, Quaternion rotation, float duration) => Invoke(MotionWarpSelector.WARP_TO_POSE, values: [position.X, position.Y, position.Z, rotation.X, rotation.Y, rotation.Z, rotation.W, duration]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "weight=0_to_1" }, ParameterCoordinates = new[] { "weight=world_axes" })]
    public void SetAxisWeight(Vector3 weight) => Invoke(MotionWarpSelector.SET_AXIS_WEIGHT, values: [weight.X, weight.Y, weight.Z]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "metersPerSecond=m/s" }, Summary = "Sets a nonnegative correction speed limit; zero is unlimited.")]
    public void SetMaxSpeed(float metersPerSecond) => Invoke(MotionWarpSelector.SET_MAX_SPEED, values: [metersPerSecond]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Cancel() => Invoke(MotionWarpSelector.CANCEL);
    /// @note 通常の数値WarpToはこの接続を保持し、進行中warpの入力だけを数値へ切り替える。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "exact_current_scene_entity", Summary = "Configures a TargetPoint without starting or resetting a warp. Null explicitly clears the reference. Live targets must be outside the owner's hierarchy.", Failure = "expired_foreign_scene_nonmarker_invalid_mode_or_live_descendant_throws_without_changes")]
    public void SetTargetPoint(GameObject? target, MotionWarpPointMode mode = MotionWarpPointMode.CAPTURED)
        => Invoke(MotionWarpSelector.SET_TARGET_POINT, RuntimeComponentValue.EnumValue(mode), related: target);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, Summary = "Starts a warp from the configured point's world pose captured during the synchronous callback. Live refresh updates pose without restarting remaining time.", Failure = "missing_inactive_or_invalid_target_returns_false_without_changing_active_warp; nonpositive_duration_nonfinite_input_or_scope_throws")]
    public bool WarpToTarget(float duration) => Invoke(MotionWarpSelector.WARP_TO_TARGET, values: [duration]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Lifetime = "exact_current_scene_entity", Failure = "null_for_unconfigured_missing_or_nonmarker_reference")]
    public GameObject? TargetPoint => Invoke(MotionWarpSelector.GET_TARGET_POINT).GameObject;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MotionWarpPointMode TargetPointMode => RuntimeComponentValue.ReadEnum<MotionWarpPointMode>(Invoke(MotionWarpSelector.GET_TARGET_POINT_MODE));
}
