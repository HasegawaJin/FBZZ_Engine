/// @file    NavMeshAgent.cs
/// @brief   NavMeshAgent の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note 位置は world m、速度は m/s、角速度は degree/s。Warp は子孫まで即時同期し、実 body がある場合は FixedUpdate のみ。
public sealed class NavMeshAgent : NativeComponent
{
    internal NavMeshAgent(GameObject owner, ulong lifetimeToken = 0) : base(owner, 9, lifetimeToken) { }
    /// @brief 目的地を設定し、NavMesh 上の経路を計算して移動を始める。
    /// @param worldPosition 目的地のワールド座標 [m]。
    public void SetDestination(Vector3 worldPosition) => Invoke(NavMeshAgentSelector.SET_DESTINATION, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
    /// @brief 経路を完全に破棄して停止する。
    public void CancelPath() => Invoke(NavMeshAgentSelector.CANCEL_PATH);
    /// @brief 経路は保持したまま移動と回転だけを一時停止する。
    public void Pause() => Invoke(NavMeshAgentSelector.PAUSE);
    /// @brief Pause で止めた移動を同じ経路から再開する。
    public void Resume() => Invoke(NavMeshAgentSelector.RESUME);
    /// @brief エージェントを経路計算なしで指定位置へ瞬間移動し、現在の経路を捨てて停止する。
    /// @param worldPosition 移動先のワールド座標 [m]。有限値であること。
    [ApiContract(ParameterUnits = new[] { "worldPosition=m" }, ParameterCoordinates = new[] { "worldPosition=world" }, Failure = "finite_world_position_required; target_with_enabled_RigidBody_requires_FixedUpdate; bodyless_target_accepts_live_Play_callback")]
    public void Warp(Vector3 worldPosition) => Invoke(NavMeshAgentSelector.WARP, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
    /// @brief 対象 GameObject の現在位置を追跡し続ける。対象が動いたときや一定間隔ごとに自動で再計算する。
    /// @param target 追跡する GameObject。
    /// @param repathInterval 再計算する最小の時間間隔 [s]。既定は 0.5。
    public void SetTarget(GameObject target, float repathInterval = 0.5f) => Invoke(NavMeshAgentSelector.SET_TARGET, values: [repathInterval], related: target);
    /// @brief 追跡を解除する。現在の経路は残り、新たな再計算だけが止まる。
    public void ClearTarget() => Invoke(NavMeshAgentSelector.CLEAR_TARGET);
    /// @brief SetTarget による追跡中か。
    [ApiContract(Call = "read")]
    public bool IsFollowingTarget() => Invoke(NavMeshAgentSelector.IS_FOLLOWING_TARGET).Flag;
    /// @brief このエージェントの種別に一致する NavMeshSurface の再ベイクを要求する。
    public void BakeNavMesh() => Invoke(NavMeshAgentSelector.BAKE_NAV_MESH);
    /// @brief Pause で一時停止中か。
    [ApiContract(Call = "read")]
    public bool IsPaused() => Invoke(NavMeshAgentSelector.IS_PAUSED).Flag;
    /// @brief 移動中か。一時停止中は false。
    [ApiContract(Call = "read")]
    public bool IsMoving() => Invoke(NavMeshAgentSelector.IS_MOVING).Flag;
    /// @brief 有効な経路を持っているか。
    [ApiContract(Call = "read")]
    public bool HasPath() => Invoke(NavMeshAgentSelector.HAS_PATH).Flag;
    /// @brief 現在の目的地へ到着したか。
    [ApiContract(Call = "read")]
    public bool HasArrived() => Invoke(NavMeshAgentSelector.HAS_ARRIVED).Flag;
    /// @brief 経路があるのに位置が変わらず、停滞していると判定されているか。
    [ApiContract(Call = "read")]
    public bool IsStuck() => Invoke(NavMeshAgentSelector.IS_STUCK).Flag;
    /// @brief 経路に沿った目的地までの残り距離 [m]。
    [ApiContract(Call = "read")]
    public float GetRemainingDistance() => Invoke(NavMeshAgentSelector.GET_REMAINING_DISTANCE).Scalar;
    /// @brief 現在の移動速度ベクトル [m/s] (ワールド)。
    [ApiContract(Units = "m/s", Call = "read")]
    public Vector3 GetVelocity() => Invoke(NavMeshAgentSelector.GET_VELOCITY).Vector3;
    /// @brief 最大移動速度を変更する。
    /// @param speed 最大速度 [m/s]。
    [ApiContract(Units = "not_applicable", ParameterUnits = new[] { "speed=m/s" })]
    public void SetSpeed(float speed) => Invoke(NavMeshAgentSelector.SET_SPEED, values: [speed]);
    /// @brief 最大移動速度 [m/s]。
    [ApiContract(Units = "m/s", Call = "read")]
    public float GetSpeed() => Invoke(NavMeshAgentSelector.GET_SPEED).Scalar;
    /// @brief 旋回速度を変更する。
    /// @param degreesPerSecond 旋回速度 [deg/s]。
    [ApiContract(ParameterUnits = new[] { "degreesPerSecond=deg/s" })]
    public void SetAngularSpeed(float degreesPerSecond) => Invoke(NavMeshAgentSelector.SET_ANGULAR_SPEED, values: [degreesPerSecond]);
    /// @brief 旋回速度 [deg/s]。
    [ApiContract(Units = "deg/s", Call = "read")]
    public float GetAngularSpeed() => Invoke(NavMeshAgentSelector.GET_ANGULAR_SPEED).Scalar;
    /// @brief 現在の目的地 (ワールド座標 [m])。
    /// @note 目的地が無いときは自身の位置ではなくゼロベクトルを返す。有無は HasPath で判別する。
    [ApiContract(Call = "read")]
    public Vector3 GetDestination() => Invoke(NavMeshAgentSelector.GET_DESTINATION).Vector3;
    /// @brief 到達と見なす目的地からの距離 [m]。
    [ApiContract(Call = "read")]
    public float GetStoppingDistance() => Invoke(NavMeshAgentSelector.GET_STOPPING_DISTANCE).Scalar;
    /// @brief 到達と見なす目的地からの距離を変更する。
    /// @param distance 停止距離 [m]。
    public void SetStoppingDistance(float distance) => Invoke(NavMeshAgentSelector.SET_STOPPING_DISTANCE, values: [distance]);
    /// @brief 通行できるエリア種別のビットマスク。-1 はすべて。
    [ApiContract(Call = "read")]
    public int GetAreaMask() => Invoke(NavMeshAgentSelector.GET_AREA_MASK).Int32;
    /// @brief 通行できるエリア種別のビットマスクを変更する。
    /// @param mask ビットマスク。-1 はすべて。
    public void SetAreaMask(int mask) => Invoke(NavMeshAgentSelector.SET_AREA_MASK, (long)mask);
    /// @brief NavMeshSensor が付いていれば、その検知で対象が見えているか。
    [ApiContract(Call = "read")]
    public bool CanSeeTarget() => Invoke(NavMeshAgentSelector.CAN_SEE_TARGET).Flag;
    /// @brief NavMeshSensor が検知した対象。検知していなければ null。
    [ApiContract(Call = "read")]
    public GameObject? GetDetectedTarget() => Invoke(NavMeshAgentSelector.GET_DETECTED_TARGET).GameObject;
}
