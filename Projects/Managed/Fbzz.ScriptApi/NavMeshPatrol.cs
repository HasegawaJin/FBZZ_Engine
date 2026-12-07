/// @file    NavMeshPatrol.cs
/// @brief   NavMeshPatrol の型付き Component facade と巡回モード。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

public enum PatrolMode { LOOP = 0, PING_PONG = 1 }

public sealed class NavMeshPatrol : NativeComponent
{
    internal NavMeshPatrol(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.NAV_MESH_PATROL, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(NavMeshPatrolSelector.GET_ENABLED).Flag; set => Invoke(NavMeshPatrolSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int CurrentIndex => Invoke(NavMeshPatrolSelector.GET_CURRENT_INDEX).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int WaypointCount => Invoke(NavMeshPatrolSelector.GET_WAYPOINT_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public PatrolMode Mode { get => RuntimeComponentValue.ReadEnum<PatrolMode>(Invoke(NavMeshPatrolSelector.GET_MODE)); set => Invoke(NavMeshPatrolSelector.SET_MODE, RuntimeComponentValue.EnumValue(value)); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "s")]
    public float WaitTime { get => Invoke(NavMeshPatrolSelector.GET_WAIT_TIME).Scalar; set => Invoke(NavMeshPatrolSelector.SET_WAIT_TIME, values: [value]); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearWaypoints() => Invoke(NavMeshPatrolSelector.CLEAR_WAYPOINTS);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "waitTime=s", "speed=m/s" }, ParameterCoordinates = new[] { "position=world" }, Summary = "Appends a waypoint; negative wait uses common wait, nonpositive speed uses Agent speed.")]
    public void AddWaypoint(Vector3 position, float waitTime = -1, float speed = -1) => Invoke(NavMeshPatrolSelector.ADD_WAYPOINT, values: [position.X, position.Y, position.Z, waitTime, speed]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m" }, ParameterCoordinates = new[] { "position=world" }, Failure = "out_of_range_returns_false_without_changes")]
    public bool SetWaypoint(int index, Vector3 position) => Invoke(NavMeshPatrolSelector.SET_WAYPOINT, index, [position.X, position.Y, position.Z]).Flag;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Restart(int startIndex = 0) => Invoke(NavMeshPatrolSelector.RESTART, startIndex);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "world", Failure = "out_of_range_returns_false_and_default_position")]
    public bool TryGetWaypoint(int index, out Vector3 position)
    {
        NativeServiceResult result = Invoke(NavMeshPatrolSelector.GET_WAYPOINT, index); position = default;
        if (!result.Flag) return false;
        position = result.Vector3; return true;
    }
}
