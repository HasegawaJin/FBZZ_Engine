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
    public void SetDestination(Vector3 worldPosition) => Invoke(NavMeshAgentSelector.SET_DESTINATION, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
    public void CancelPath() => Invoke(NavMeshAgentSelector.CANCEL_PATH);
    public void Pause() => Invoke(NavMeshAgentSelector.PAUSE);
    public void Resume() => Invoke(NavMeshAgentSelector.RESUME);
    [ApiContract(ParameterUnits = new[] { "worldPosition=m" }, ParameterCoordinates = new[] { "worldPosition=world" }, Failure = "finite_world_position_required; target_with_enabled_RigidBody_requires_FixedUpdate; bodyless_target_accepts_live_Play_callback")]
    public void Warp(Vector3 worldPosition) => Invoke(NavMeshAgentSelector.WARP, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
    public void SetTarget(GameObject target, float repathInterval = 0.5f) => Invoke(NavMeshAgentSelector.SET_TARGET, values: [repathInterval], related: target);
    public void ClearTarget() => Invoke(NavMeshAgentSelector.CLEAR_TARGET);
    [ApiContract(Call = "read")]
    public bool IsFollowingTarget() => Invoke(NavMeshAgentSelector.IS_FOLLOWING_TARGET).Flag;
    public void BakeNavMesh() => Invoke(NavMeshAgentSelector.BAKE_NAV_MESH);
    [ApiContract(Call = "read")]
    public bool IsPaused() => Invoke(NavMeshAgentSelector.IS_PAUSED).Flag;
    [ApiContract(Call = "read")]
    public bool IsMoving() => Invoke(NavMeshAgentSelector.IS_MOVING).Flag;
    [ApiContract(Call = "read")]
    public bool HasPath() => Invoke(NavMeshAgentSelector.HAS_PATH).Flag;
    [ApiContract(Call = "read")]
    public bool HasArrived() => Invoke(NavMeshAgentSelector.HAS_ARRIVED).Flag;
    [ApiContract(Call = "read")]
    public bool IsStuck() => Invoke(NavMeshAgentSelector.IS_STUCK).Flag;
    [ApiContract(Call = "read")]
    public float GetRemainingDistance() => Invoke(NavMeshAgentSelector.GET_REMAINING_DISTANCE).Scalar;
    [ApiContract(Units = "m/s", Call = "read")]
    public Vector3 GetVelocity() => Invoke(NavMeshAgentSelector.GET_VELOCITY).Vector3;
    [ApiContract(Units = "not_applicable", ParameterUnits = new[] { "speed=m/s" })]
    public void SetSpeed(float speed) => Invoke(NavMeshAgentSelector.SET_SPEED, values: [speed]);
    [ApiContract(Units = "m/s", Call = "read")]
    public float GetSpeed() => Invoke(NavMeshAgentSelector.GET_SPEED).Scalar;
    [ApiContract(ParameterUnits = new[] { "degreesPerSecond=deg/s" })]
    public void SetAngularSpeed(float degreesPerSecond) => Invoke(NavMeshAgentSelector.SET_ANGULAR_SPEED, values: [degreesPerSecond]);
    [ApiContract(Units = "deg/s", Call = "read")]
    public float GetAngularSpeed() => Invoke(NavMeshAgentSelector.GET_ANGULAR_SPEED).Scalar;
    [ApiContract(Call = "read")]
    public Vector3 GetDestination() => Invoke(NavMeshAgentSelector.GET_DESTINATION).Vector3;
    [ApiContract(Call = "read")]
    public float GetStoppingDistance() => Invoke(NavMeshAgentSelector.GET_STOPPING_DISTANCE).Scalar;
    public void SetStoppingDistance(float distance) => Invoke(NavMeshAgentSelector.SET_STOPPING_DISTANCE, values: [distance]);
    [ApiContract(Call = "read")]
    public int GetAreaMask() => Invoke(NavMeshAgentSelector.GET_AREA_MASK).Int32;
    public void SetAreaMask(int mask) => Invoke(NavMeshAgentSelector.SET_AREA_MASK, (long)mask);
    [ApiContract(Call = "read")]
    public bool CanSeeTarget() => Invoke(NavMeshAgentSelector.CAN_SEE_TARGET).Flag;
    [ApiContract(Call = "read")]
    public GameObject? GetDetectedTarget() => Invoke(NavMeshAgentSelector.GET_DETECTED_TARGET).GameObject;
}
