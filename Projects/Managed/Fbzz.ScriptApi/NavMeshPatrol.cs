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

/// @brief 巡回経路の辿り方。LOOP は最後の点の次に最初へ戻り、PING_PONG は端で折り返す。
public enum PatrolMode { LOOP = 0, PING_PONG = 1 }

/// @brief NavMeshAgent に経由点を順に巡回させる Component の型付き facade。書き込み系は Play 中だけ許可される。
public sealed class NavMeshPatrol : NativeComponent
{
    internal NavMeshPatrol(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.NAV_MESH_PATROL, lifetimeToken) { }
    /// @brief 巡回を進めるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(NavMeshPatrolSelector.GET_ENABLED).Flag; set => Invoke(NavMeshPatrolSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 現在向かっている経由点の添字。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int CurrentIndex => Invoke(NavMeshPatrolSelector.GET_CURRENT_INDEX).Int32;
    /// @brief 経由点の数。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int WaypointCount => Invoke(NavMeshPatrolSelector.GET_WAYPOINT_COUNT).Int32;
    /// @brief 巡回の辿り方。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public PatrolMode Mode { get => RuntimeComponentValue.ReadEnum<PatrolMode>(Invoke(NavMeshPatrolSelector.GET_MODE)); set => Invoke(NavMeshPatrolSelector.SET_MODE, RuntimeComponentValue.EnumValue(value)); }
    /// @brief 経由点ごとの指定がないときの待機時間 [s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "s")]
    public float WaitTime { get => Invoke(NavMeshPatrolSelector.GET_WAIT_TIME).Scalar; set => Invoke(NavMeshPatrolSelector.SET_WAIT_TIME, values: [value]); }
    /// @brief 経由点をすべて消す。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearWaypoints() => Invoke(NavMeshPatrolSelector.CLEAR_WAYPOINTS);
    /// @brief 経由点を末尾に追加する。
    /// @param position 経由点のワールド座標 [m]。
    /// @param waitTime 到着後の待機時間 [s]。負値なら WaitTime を使う。
    /// @param speed この点へ向かう速度 [m/s]。0 以下ならエージェントの速度を使う。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "waitTime=s", "speed=m/s" }, ParameterCoordinates = new[] { "position=world" }, Summary = "Appends a waypoint; negative wait uses common wait, nonpositive speed uses Agent speed.")]
    public void AddWaypoint(Vector3 position, float waitTime = -1, float speed = -1) => Invoke(NavMeshPatrolSelector.ADD_WAYPOINT, values: [position.X, position.Y, position.Z, waitTime, speed]);
    /// @brief 既存の経由点の位置を差し替える。
    /// @param index 経由点の添字。
    /// @param position 新しいワールド座標 [m]。
    /// @return 範囲外なら変更せず false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m" }, ParameterCoordinates = new[] { "position=world" }, Failure = "out_of_range_returns_false_without_changes")]
    public bool SetWaypoint(int index, Vector3 position) => Invoke(NavMeshPatrolSelector.SET_WAYPOINT, index, [position.X, position.Y, position.Z]).Flag;
    /// @brief 巡回を指定の経由点からやり直す。
    /// @param startIndex 開始する経由点の添字。既定は 0。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Restart(int startIndex = 0) => Invoke(NavMeshPatrolSelector.RESTART, startIndex);
    /// @brief 経由点のワールド座標を取得する。
    /// @param index 経由点の添字。
    /// @param position 取得した座標 [m]。範囲外なら既定値。
    /// @return 取得できたら true。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "world", Failure = "out_of_range_returns_false_and_default_position")]
    public bool TryGetWaypoint(int index, out Vector3 position)
    {
        NativeServiceResult result = Invoke(NavMeshPatrolSelector.GET_WAYPOINT, index); position = default;
        if (!result.Flag) return false;
        position = result.Vector3; return true;
    }
}
