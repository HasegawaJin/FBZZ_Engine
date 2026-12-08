/// @file    AiCrowd.cs
/// @brief   Caller-owned crowd snapshots, movement policies and one-call native simulation.
/// @author  Hasegawa Jin
/// @date    2026-10-11
using System;
using System.Runtime.InteropServices;

namespace Fbzz.AI;

/// @brief 個体が判断で選ぶ行動の意図。WANDER はうろつく、SEEK は目標へ向かう、ARRIVE は目標へ到着して止まる、PURSUE は対象を追う、FLEE は脅威から逃げる、HOLD はその場に留まる、EXTERNAL は ExternalVelocity で動かす。
public enum AiCrowdIntent : uint { WANDER, SEEK, ARRIVE, PURSUE, FLEE, HOLD, EXTERNAL }
/// @brief 意図から決まる操舵の行動モード。CRUISE は巡航、FLEE は逃走、PURSUE は追跡、ARRIVE は到着、HOLD は静止。
public enum AiCrowdMode : uint { CRUISE, FLEE, PURSUE, ARRIVE, HOLD }
/// @brief AiCrowdAgent.Flags のビット。ACTIVE は更新の対象、REQUEST_DECISION は次のステップで判断を要求、OVERRIDE_STEERING は操舵を上書きする。
[Flags]
public enum AiCrowdFlags : uint { NONE = 0, ACTIVE = 1, REQUEST_DECISION = 2, OVERRIDE_STEERING = 4 }
/// @brief AiCrowdAgent.Events のビット。直近のステップで起きた出来事で、MODE_CHANGED は行動モードの変化、THREAT_ENTERED は脅威の影響下に入った、THREAT_LEFT は脅威の影響から出た、ARRIVED は目標に到着した、CONSTRAINED は壁や障害物で拘束された、RECOVERED は拘束から復帰した。
[Flags]
public enum AiCrowdEvents : uint { NONE = 0, MODE_CHANGED = 1, THREAT_ENTERED = 2, THREAT_LEFT = 4, ARRIVED = 8, CONSTRAINED = 16, RECOVERED = 32 }

/// @brief 群衆のシミュレーション設定。1 つの群衆は 1 つの生息域を持つ。距離はワールド空間の [m]、間隔は [s]、速度は [m/s]。
/// @note Distances are world meters, intervals seconds and velocities meters per second; one crowd has one habitat.
[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct AiCrowdSettings
{
    /// @brief Minimum は生息域の最小角 (ワールド座標) [m]。
    /// Maximum は生息域の最大角 (ワールド座標) [m]。
    /// Observer は観測者のワールド座標 [m]で、判断間隔の距離段階を決める。
    public Vector3 Minimum, Maximum, Observer;
    /// @brief NearDistance は観測者からこの距離 [m] 以内を近距離段階とする。
    /// MidDistance は観測者からこの距離 [m] 以内を中距離段階とする。NearDistance 以上であること。
    /// NearInterval は近距離段階の判断間隔 [s]。
    /// MidInterval は中距離段階の判断間隔 [s]。
    /// FarInterval は遠距離段階の判断間隔 [s]。
    /// MaximumDelta は 1 ステップで進める時間の上限 [s]で、(0, 1] の範囲。
    /// DeltaSeconds は Step が経過時間で上書きするので、直接設定しない。
    public float NearDistance, MidDistance, NearInterval, MidInterval, FarInterval, MaximumDelta, DeltaSeconds;
    /// @brief MaximumDecisions は 1 ステップで行える判断回数の上限。
    /// CandidateLimit は近傍探索で検査する候補数の上限。
    /// NeighborLimit は近傍として採用する個体数の上限で、CandidateLimit 以下であること。
    /// DecisionCursor は判断を始める個体の開始位置。Step が次回の位置で更新するので、通常は設定しない。
    public uint MaximumDecisions, CandidateLimit, NeighborLimit, DecisionCursor;
    /// @brief FearDecay は恐怖の減衰速度 [1/s]。
    /// ThreatMemory は恐怖を受け取った個体が脅威を覚えておく時間 [s]。
    /// AvoidanceLookahead は障害物回避で現在速度から先読みする時間 [s]。
    public float FearDecay, ThreatMemory, AvoidanceLookahead;
    internal uint Reserved;

    /// @brief 既定の設定を作る。生息域は X, Z が -50 から 50 [m]、Y が -20 から 0 [m]で、判断は近距離 10 Hz・中距離 4 Hz・遠距離 1 Hz、操舵は連続して行う。
    /// @return 既定の設定。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Coordinate = "world", Summary = "Create a bounded habitat with 10/4/1 Hz decisions and continuous steering.")]
    public static AiCrowdSettings CreateDefault() => new()
    {
        Minimum = new(-50, -20, -50), Maximum = new(50, 0, 50), NearDistance = 25, MidDistance = 85,
        NearInterval = 0.1f, MidInterval = 0.25f, FarInterval = 1, MaximumDelta = 0.1f,
        MaximumDecisions = 256, CandidateLimit = 36, NeighborLimit = 12,
        FearDecay = 0.5f, ThreatMemory = 1.5f, AvoidanceLookahead = 0.5f
    };
}

/// @brief 種別や移動の方針を決める操舵プロファイル。MaximumTurnRate は [rad/s] で、判断の間も加速度は制限される。
/// @note MaximumTurnRate is radians per second; steering remains acceleration-limited between decisions.
[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct AiCrowdProfile
{
    /// @brief NeighborRadius は近傍とみなす半径 [m]。
    /// SeparationRadius はこの距離 [m] 以内の個体から離れる半径。
    /// Cohesion は近傍の重心へ寄る結合の重み。
    /// Alignment は近傍の向きに合わせる整列の重み。
    /// Separation は近傍から離れる分離の重み。
    /// GoalWeight は目標方向へ向かう重み。
    public float NeighborRadius, SeparationRadius, Cohesion, Alignment, Separation, GoalWeight;
    /// @brief CruiseSpeed は巡航時の速さ [m/s]。
    /// FleeSpeed は逃走時の速さ [m/s]。
    /// MaximumAcceleration は加速度の上限 [m/s^2]。
    /// MaximumTurnRate は旋回速度の上限 [rad/s]。
    /// ArrivalRadius は目標に到着したとみなす半径 [m]。
    /// SlowingRadius は目標へ向かう際に減速を始める半径 [m]。
    public float CruiseSpeed, FleeSpeed, MaximumAcceleration, MaximumTurnRate, ArrivalRadius, SlowingRadius;
    /// @brief BodyRadius は障害物回避と床・天井への余白に使う体半径 [m]。
    /// FloorOffset は床からの目標高さ [m]。
    /// FloorAttraction は床へ引き寄せる強さ [1/s]。
    public float BodyRadius, FloorOffset, FloorAttraction;
    /// @brief 1 のとき床の高さに追従する。0 か 1 であること。
    public uint FollowFloor;

    /// @brief 自由に泳ぐ・飛ぶ移動のプロファイルを作る。種ごとに公開フィールドを調整して使う。
    /// @return 既定の値を入れたプロファイル。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Summary = "Create freely swimming or flying movement; species may adjust public fields.")]
    public static AiCrowdProfile CreateSwimming() => new()
    {
        NeighborRadius = 2, SeparationRadius = 0.6f, Cohesion = 0.4f, Alignment = 0.5f, Separation = 1.2f,
        GoalWeight = 1, CruiseSpeed = 1, FleeSpeed = 2, MaximumAcceleration = 3, MaximumTurnRate = 2,
        ArrivalRadius = 0.2f, SlowingRadius = 2, BodyRadius = 0.15f, FloorOffset = 0.3f, FloorAttraction = 2
    };

    /// @brief 呼び出し側がサンプルした床の高さの範囲に沿って動くプロファイルを作る。地形への問い合わせは行わない。
    /// @return FollowFloor を 1 にしたプロファイル。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Summary = "Create movement along a caller-sampled floor envelope; this does not perform terrain queries.")]
    public static AiCrowdProfile CreateFloorFollowing()
    {
        AiCrowdProfile profile = CreateSwimming();
        profile.FollowFloor = 1;
        return profile;
    }
}

/// @brief 群衆の個体 1 体分の状態。Floor と Ceiling は地形からキャッシュしたワールド Y の範囲で、Seed・タイマー・脅威の記憶は個体ごとに持つ。SensedIndex は検査した候補の中の最近傍で、全体で最も近い個体とは限らない。DecisionAge はその判断の新しさ [s]。
/// @note Floor and Ceiling are cached world-Y envelopes; Seed, timers and threat memory belong to each slot.
/// @note SensedIndex identifies a slot among bounded tested candidates, not a globally closest target; DecisionAge is its freshness in seconds.
[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct AiCrowdAgent
{
    /// @brief Position は現在位置 (ワールド座標) [m]。
    /// Velocity は現在速度 [m/s]。
    /// DesiredVelocity は判断で決めた目標速度 [m/s]で、操舵はこれへ近づける。
    /// Goal は移動先 (ワールド座標) [m]。
    /// Target は追跡や逃走の対象の位置 [m]。
    /// TargetVelocity は追跡対象の速度 [m/s]で、移動先の予測に使う。
    /// ExternalVelocity は外部から与える速度 [m/s]で、EXTERNAL の意図のときに使う。
    /// DangerPosition は直近の脅威の位置 [m]で、逃走方向の基準になる。
    public Vector3 Position, Velocity, DesiredVelocity, Goal, Target, TargetVelocity, ExternalVelocity, DangerPosition;
    /// @brief Floor は移動できる下限のワールド Y [m]。
    /// Ceiling は移動できる上限のワールド Y [m]。
    /// Fear は恐怖の強さで、時間とともに減衰する。
    /// DecisionIn は次の判断までの残り時間 [s]。
    /// DecisionAge は直近の判断からの経過時間 [s]。
    /// ThreatIn は脅威の記憶が残る時間 [s]で、正の間は脅威を受けているとみなす。
    /// StuckSeconds は拘束されて動けない連続時間 [s]。
    public float Floor, Ceiling, Fear, DecisionIn, DecisionAge, ThreatIn, StuckSeconds;
    /// @brief Seed は個体ごとの乱数の種。
    /// Group はグループ番号で、近傍の絞り込みに使う。
    /// Profile は SetProfile で設定したプロファイルの添字。
    public uint Seed, Group, Profile;
    /// @brief 現在の意図。
    public AiCrowdIntent Intent;
    /// @brief 状態のビット。
    public AiCrowdFlags Flags;
    /// @brief 直近のステップで発生した出来事のビット。
    public AiCrowdEvents Events;
    /// @brief 現在の行動モード。
    public AiCrowdMode Mode;
    /// @brief 近傍検知の対象グループ。UInt32.MaxValue なら全グループ。
    public uint SenseGroup;
    /// @brief 検知した最近傍の個体のスナップショットでの添字。見つからなければ -1。
    public int SensedIndex;
    /// @brief 検知した最近傍の個体までの距離 [m]。
    public float SensedDistance;

    /// @brief ACTIVE な個体を初期化して作る。目標は現在位置で、床は -20 から 0 [m]。
    /// @param position 初期位置 (ワールド座標) [m]。
    /// @param profile 使うプロファイルの添字。
    /// @param group グループ番号。
    /// @param seed 乱数の種。
    /// @return 初期化した個体。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Coordinate = "world", ParameterUnits = new[] { "position=m" })]
    public static AiCrowdAgent Create(Vector3 position, uint profile = 0, uint group = 0, uint seed = 1) => new()
    {
        Position = position, Goal = position, Floor = -20, Ceiling = 0, Seed = seed, Profile = profile,
        Group = group, Flags = AiCrowdFlags.ACTIVE, SenseGroup = uint.MaxValue, SensedIndex = -1
    };
}

/// @brief 個体に恐怖を与える球状の脅威。Group が UInt32.MaxValue なら全グループに作用し、Strength は 0 から 1 の恐怖の値。
/// @note Group=UInt32.MaxValue affects every group; strength is a zero-to-one fear value.
[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct AiCrowdThreat
{
    /// @brief 脅威の中心 (ワールド座標) [m]。
    public Vector3 Position;
    /// @brief Radius は脅威の影響半径 [m]。
    /// Strength は与える恐怖の強さ (0 から 1)。
    /// Memory は影響を受けた個体が脅威を覚えておく時間 [s]。
    public float Radius, Strength, Memory;
    /// @brief 対象のグループ。UInt32.MaxValue なら全グループ。
    public uint Group;
    /// @brief 脅威を作る。
    /// @param position 脅威の中心 (ワールド座標) [m]。
    /// @param radius 影響半径 [m]。
    /// @param strength 恐怖の強さ (0 から 1)。
    /// @param memory 脅威を覚えておく時間 [s]。
    /// @param group 対象のグループ。既定は全グループ。
    /// @return 脅威。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Coordinate = "world", ParameterUnits = new[] { "position=m", "radius=m", "memory=s", "strength=ratio" })]
    public static AiCrowdThreat Create(Vector3 position, float radius = 5, float strength = 1, float memory = 1.5f, uint group = uint.MaxValue)
        => new() { Position = position, Radius = radius, Strength = strength, Memory = memory, Group = group };
}

/// @brief 個体が避ける球状の障害物。範囲の限られた局所的な回避に使うもので、経路探索や物理の衝突形状ではない。
/// @note These world-space spheres provide bounded local avoidance, not navigation or a physics collision shape.
[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct AiCrowdObstacle
{
    /// @brief 障害物球の中心 (ワールド座標) [m]。
    public Vector3 Position;
    /// @brief 障害物球の半径 [m]。
    public float Radius;
}

/// @brief 直近の Step の処理量と運動の最大値。
[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct AiCrowdStats
{
    /// @brief Decisions は実行した判断の回数。
    /// CandidateTests は近傍候補を検査した回数。
    /// Neighbors は採用した近傍の数。
    /// DeferredDecisions は予算超過で次回へ持ち越した判断の数。
    /// Constraints は壁や障害物で拘束された回数。
    /// Recoveries は拘束から復帰した回数。
    /// ThreatReactions は脅威に反応した回数。
    /// OccupiedCells は占有された空間格子セルの数。
    /// DecisionCursor は次回の判断開始位置。
    public uint Decisions, CandidateTests, Neighbors, DeferredDecisions, Constraints, Recoveries, ThreatReactions, OccupiedCells, DecisionCursor;
    /// @brief MaximumAcceleration はこのステップでの加速度の最大値 [m/s^2]。
    /// MaximumTurn はこのステップでの旋回量の最大値 [rad/s]。
    public float MaximumAcceleration, MaximumTurn;
}

/// @brief 多数の個体の判断と連続的な操舵を、まとめて 1 回の転送で進める群衆シミュレーション。ネイティブ側の識別子・GameObject・コールバックは保持せず、固定長のスナップショットを 2 つ持つ。
/// @note Step と編集は単一スレッドで行い、Step が成功したら Snapshot を取り直す。
/// @note No native identity, GameObject or callback is retained; this managed object owns two fixed-size snapshots.
/// @note Step and managed edits are single-threaded; reacquire Snapshot after any successful Step.
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/overview-of-mass-gameplay-in-unreal-engine Data-oriented batches and decision LOD.
public sealed class AiCrowd
{
    AiCrowdAgent[] m_agents, m_next;
    readonly AiCrowdProfile[] m_profiles;
    readonly AiCrowdThreat[] m_threats = new AiCrowdThreat[AiCrowdWire.MAX_THREATS];
    readonly AiCrowdObstacle[] m_obstacles = new AiCrowdObstacle[AiCrowdWire.MAX_OBSTACLES];
    int m_threatCount, m_obstacleCount;
    bool m_inFlight;
    AiCrowdSettings m_settings = AiCrowdSettings.CreateDefault();
    AiCrowdStats m_stats;

    /// @brief 個体数とプロファイル数を指定して群衆を作る。個体は原点に、プロファイルは CreateSwimming の値で初期化される。
    /// @param agentCount 個体数。0 から 4096。範囲外は ArgumentOutOfRangeException。
    /// @param profileCount プロファイルの数。1 から 64。範囲外は ArgumentOutOfRangeException。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "ArgumentOutOfRangeException_for_agents_outside_0_to_4096_or_profiles_outside_1_to_64", Lifetime = "caller_owned_managed_object")]
    public AiCrowd(int agentCount, int profileCount = 1)
    {
        if (agentCount < 0 || agentCount > AiCrowdWire.MAX_AGENTS) throw new ArgumentOutOfRangeException(nameof(agentCount));
        if (profileCount < 1 || profileCount > AiCrowdWire.MAX_PROFILES) throw new ArgumentOutOfRangeException(nameof(profileCount));
        m_agents = new AiCrowdAgent[agentCount]; m_next = new AiCrowdAgent[agentCount];
        m_profiles = new AiCrowdProfile[profileCount];
        Array.Fill(m_profiles, AiCrowdProfile.CreateSwimming());
        for (int index = 0; index < agentCount; index++) m_agents[index] = AiCrowdAgent.Create(default, seed: (uint)index + 1);
    }

    /// @brief 個体数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int Count => m_agents.Length;
    /// @brief プロファイルの数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int ProfileCount => m_profiles.Length;
    /// @brief 設定されている脅威の数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int ThreatCount => m_threatCount;
    /// @brief 設定されている障害物の数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int ObstacleCount => m_obstacleCount;
    /// @brief シミュレーションの設定。Step の最中には変更できない。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Write = "any")]
    public AiCrowdSettings Settings { get => m_settings; set { RequireIdle(); m_settings = value; } }
    /// @brief 直近に成功した Step の統計。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public AiCrowdStats Stats => m_stats;
    /// @brief 現在の個体のスナップショット。次に Step が成功するまで有効な借用で、成功したら取り直す。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Lifetime = "borrowed_until_next_successful_Step")]
    public ReadOnlySpan<AiCrowdAgent> Snapshot => m_agents;
    /// @brief 個体の状態を返す。
    /// @param index 個体の添字。範囲外は ArgumentOutOfRangeException。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "ArgumentOutOfRangeException_for_invalid_slot")]
    public AiCrowdAgent GetAgent(int index) => m_agents[Slot(index, Count)];
    /// @brief 個体の状態を書き換える。Step の最中には呼べない。
    /// @param index 個体の添字。範囲外は ArgumentOutOfRangeException。
    /// @param agent 設定する状態。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "ArgumentOutOfRangeException_for_invalid_slot")]
    public void SetAgent(int index, AiCrowdAgent agent) { RequireIdle(); m_agents[Slot(index, Count)] = agent; }
    /// @brief プロファイルを返す。
    /// @param index プロファイルの添字。範囲外は ArgumentOutOfRangeException。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "ArgumentOutOfRangeException_for_invalid_slot")]
    public AiCrowdProfile GetProfile(int index) => m_profiles[Slot(index, ProfileCount)];
    /// @brief プロファイルを書き換える。Step の最中には呼べない。
    /// @param index プロファイルの添字。範囲外は ArgumentOutOfRangeException。
    /// @param profile 設定するプロファイル。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "ArgumentOutOfRangeException_for_invalid_slot")]
    public void SetProfile(int index, AiCrowdProfile profile) { RequireIdle(); m_profiles[Slot(index, ProfileCount)] = profile; }

    /// @brief 脅威の一覧を差し替える。Step の最中には呼べない。
    /// @param threats 脅威。最大 64 個。
    /// @return 設定できれば true。個数が多すぎるときは何も変えずに false。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "false_over_64_without_changes")]
    public bool SetThreats(ReadOnlySpan<AiCrowdThreat> threats)
    {
        RequireIdle();
        if (threats.Length > m_threats.Length) return false;
        threats.CopyTo(m_threats); m_threatCount = threats.Length; return true;
    }

    /// @brief 障害物の一覧を差し替える。Step の最中には呼べない。
    /// @param obstacles 障害物。最大 256 個。
    /// @return 設定できれば true。個数が多すぎるときは何も変えずに false。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "false_over_256_without_changes")]
    public bool SetObstacles(ReadOnlySpan<AiCrowdObstacle> obstacles)
    {
        RequireIdle();
        if (obstacles.Length > m_obstacles.Length) return false;
        obstacles.CopyTo(m_obstacles); m_obstacleCount = obstacles.Length; return true;
    }

    /// @brief 全個体のワールド座標の位置を書き出す。
    /// @param positions 出力先 [m]。個体数以上の長さが必要。
    /// @return 書き出せれば true。バッファが短いときは何も書かずに false。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Coordinate = "world", Failure = "false_for_short_buffer_without_changes", ParameterUnits = new[] { "positions=m" })]
    public bool CopyPositions(Span<Vector3> positions)
    {
        if (positions.Length < Count) return false;
        for (int index = 0; index < Count; index++) positions[index] = m_agents[index].Position;
        return true;
    }

    /// @brief 群衆を 1 ステップ進める。ネイティブへの転送は 1 回で、成功すると出力でスナップショットが一括して置き換わる。出来事 (Events) はこのステップで起きたものだけで、Script のコールバックは呼ばない。Play 中だけ呼べる。
    /// @param deltaSeconds 経過時間 [s]。移動の時間は MaximumDelta で打ち切るが、判断と脅威のタイマーには渡した値をそのまま使う。
    /// @return 進められれば true。数値や設定が不正なときは何も変えずに false。
    /// @note One native transfer; successful output replaces the snapshot atomically. Events describe only this step and invoke no script callbacks.
    /// @note Movement delta above MaximumDelta is clamped; decision and threat clocks retain the supplied elapsed seconds.
    [ApiContract(Purity = ApiPurity.ENGINE, RunModes = new[] { "Play" }, Call = "live", Coordinate = "world", ParameterUnits = new[] { "deltaSeconds=s" }, Failure = "false_for_invalid_numeric_or_policy_input_without_changes;_invalid_scope_or_unavailable_bridge_throws", Lifetime = "current_callback_thread")]
    public bool Step(float deltaSeconds)
    {
        RequireIdle();
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (scope.Bridge is not IScriptAiCrowdNativeBridge bridge) throw new NotSupportedException("This Host does not support AiCrowd.");
        AiCrowdSettings settings = m_settings;
        settings.DeltaSeconds = deltaSeconds;
        m_inFlight = true;
        try
        {
            if (!bridge.StepCrowd(scope, settings, m_profiles, m_agents, m_threats.AsSpan(0, m_threatCount),
                m_obstacles.AsSpan(0, m_obstacleCount), m_next, out AiCrowdStats stats)) return false;
            (m_agents, m_next) = (m_next, m_agents);
            settings.DecisionCursor = stats.DecisionCursor; m_settings = settings; m_stats = stats;
            return true;
        }
        finally { m_inFlight = false; }
    }

    void RequireIdle() { if (m_inFlight) throw new InvalidOperationException("AiCrowd is already stepping."); }
    static int Slot(int index, int count) => (uint)index < (uint)count ? index : throw new ArgumentOutOfRangeException(nameof(index));
}

internal interface IScriptAiCrowdNativeBridge
{
    bool StepCrowd(ScriptExecutionScope scope, AiCrowdSettings settings, ReadOnlySpan<AiCrowdProfile> profiles,
        ReadOnlySpan<AiCrowdAgent> agents, ReadOnlySpan<AiCrowdThreat> threats, ReadOnlySpan<AiCrowdObstacle> obstacles,
        Span<AiCrowdAgent> output, out AiCrowdStats stats);
}

internal static class AiCrowdWire
{
    internal const int VERSION = 1, HEADER_BYTES = 48, SETTINGS_BYTES = 96, PROFILE_BYTES = 64, AGENT_BYTES = 164,
        THREAT_BYTES = 28, OBSTACLE_BYTES = 16, STATS_BYTES = 44, MAX_AGENTS = 4096, MAX_PROFILES = 64,
        MAX_THREATS = 64, MAX_OBSTACLES = 256, MAX_PACKET_BYTES = 1024 * 1024;
}
