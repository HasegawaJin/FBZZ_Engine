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

/// @brief TargetPoint の姿勢をいつ確定するか。CAPTURED はワープの開始時に確定し、LIVE はワープの実行中も追従する。
public enum MotionWarpPointMode { CAPTURED = 0, LIVE = 1 }

/// @brief ルートモーションに補正を加えて、キャラクターを目標の位置・向きへ寄せる MotionWarp の型付き facade。
public sealed class MotionWarp : NativeComponent
{
    internal MotionWarp(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.MOTION_WARP, lifetimeToken) { }
    /// @brief ルートモーションの補正を有効にするか。書き込みは Play 中だけ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(MotionWarpSelector.GET_ENABLED).Flag; set => Invoke(MotionWarpSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief ワープの補正を実行中か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsWarping => Invoke(MotionWarpSelector.GET_IS_WARPING).Flag;
    /// @brief ワープの残り時間 [s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float RemainingTime => Invoke(MotionWarpSelector.GET_REMAINING_TIME).Scalar;
    /// @brief ワープの目標位置までの残り距離 [m]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float RemainingDistance => Invoke(MotionWarpSelector.GET_REMAINING_DISTANCE).Scalar;
    /// @brief 指定した位置へ、指定時間で寄せる。TargetPoint の LIVE 追従は数値入力に切り替わる。Play 中だけ呼べる。
    /// @param position 目標の位置 (ワールド座標) [m]。
    /// @param duration 寄せる時間 [s]。0 以下や非有限値は例外になる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "duration=s" }, ParameterCoordinates = new[] { "position=world" }, Failure = "nonpositive_duration_or_nonfinite_input_throws; expired_row_or_scope_throws")]
    public void WarpTo(Vector3 position, float duration) => Invoke(MotionWarpSelector.WARP_TO, values: [position.X, position.Y, position.Z, duration]);
    /// @brief 指定した位置と向きへ、指定時間で寄せる。Play 中だけ呼べる。
    /// @param position 目標の位置 (ワールド座標) [m]。
    /// @param rotation 目標の向き (ワールド座標)。有限で、正規化できる値。
    /// @param duration 寄せる時間 [s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "duration=s" }, ParameterCoordinates = new[] { "position=world", "rotation=world" }, Summary = "Starts position and rotation correction using a finite nondegenerate normalized pose.")]
    public void WarpToPose(Vector3 position, Quaternion rotation, float duration) => Invoke(MotionWarpSelector.WARP_TO_POSE, values: [position.X, position.Y, position.Z, rotation.X, rotation.Y, rotation.Z, rotation.W, duration]);
    /// @brief 補正を掛ける軸ごとの重みを設定する。Play 中だけ呼べる。
    /// @param weight ワールドの X, Y, Z 軸それぞれの重み (0 から 1)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "weight=0_to_1" }, ParameterCoordinates = new[] { "weight=world_axes" })]
    public void SetAxisWeight(Vector3 weight) => Invoke(MotionWarpSelector.SET_AXIS_WEIGHT, values: [weight.X, weight.Y, weight.Z]);
    /// @brief 補正の速度の上限を設定する。Play 中だけ呼べる。
    /// @param metersPerSecond 速度の上限 [m/s]。0 は無制限。負値は拒否される。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "metersPerSecond=m/s" }, Summary = "Sets a nonnegative correction speed limit; zero is unlimited.")]
    public void SetMaxSpeed(float metersPerSecond) => Invoke(MotionWarpSelector.SET_MAX_SPEED, values: [metersPerSecond]);
    /// @brief 実行中のワープを中止する。Play 中だけ呼べる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Cancel() => Invoke(MotionWarpSelector.CANCEL);
    /// @brief ワープ先の TargetPoint を設定する。ワープの開始や残り時間のリセットはしない。null で参照を外す。Play 中だけ呼べる。
    /// @param target ワープ先の TargetPoint を持つオブジェクト。LIVE の場合は所有者の階層の外にあること。
    /// @param mode 姿勢の確定方法。
    /// @note 通常の数値WarpToはこの接続を保持し、進行中warpの入力だけを数値へ切り替える。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "exact_current_scene_entity", Summary = "Configures a TargetPoint without starting or resetting a warp. Null explicitly clears the reference. Live targets must be outside the owner's hierarchy.", Failure = "expired_foreign_scene_nonmarker_invalid_mode_or_live_descendant_throws_without_changes")]
    public void SetTargetPoint(GameObject? target, MotionWarpPointMode mode = MotionWarpPointMode.CAPTURED)
        => Invoke(MotionWarpSelector.SET_TARGET_POINT, RuntimeComponentValue.EnumValue(mode), related: target);
    /// @brief 設定済みの TargetPoint の姿勢を目標にワープを始める。CAPTURED はこの同期 callback で姿勢を確定し、LIVE はワープ中に姿勢を更新する (残り時間は戻らない)。Play 中だけ呼べる。
    /// @param duration 寄せる時間 [s]。
    /// @return 始められれば true。TargetPoint が無い・無効なときは false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, Summary = "Starts a warp from the configured point's world pose captured during the synchronous callback. Live refresh updates pose without restarting remaining time.", Failure = "missing_inactive_or_invalid_target_returns_false_without_changing_active_warp; nonpositive_duration_nonfinite_input_or_scope_throws")]
    public bool WarpToTarget(float duration) => Invoke(MotionWarpSelector.WARP_TO_TARGET, values: [duration]).Flag;
    /// @brief 設定済みの TargetPoint のオブジェクト。未設定・見つからない・TargetPoint ではない参照なら null。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Lifetime = "exact_current_scene_entity", Failure = "null_for_unconfigured_missing_or_nonmarker_reference")]
    public GameObject? TargetPoint => Invoke(MotionWarpSelector.GET_TARGET_POINT).GameObject;
    /// @brief TargetPoint の姿勢の確定方法。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MotionWarpPointMode TargetPointMode => RuntimeComponentValue.ReadEnum<MotionWarpPointMode>(Invoke(MotionWarpSelector.GET_TARGET_POINT_MODE));
}
