/// @file    RagdollControls.cs
/// @brief   部位目標・外力・支持観測・独立把持の公開API。
/// @author  Hasegawa Jin
/// @date    2026-11-03
using System;
using System.Globalization;
namespace Fbzz;

/// @note Null は各骨の通常駆動から継承する。数値の 0 と false は明示的な設定。
public struct RagdollBodyDrivePatch
{
    /// @brief この骨の駆動を有効にするか。null なら骨ごとの通常の設定を引き継ぐ。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool? Enabled;
    /// @brief 目標を解釈する空間。null なら通常の設定を引き継ぐ。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public RagdollDriveSpace? Space;
    /// @brief 位置 (LinearFrequency) と回転 (AngularFrequency) を目標へ引き戻すばねの周波数 [Hz]。null なら通常の設定を引き継ぎ、0 ならその駆動は止まる。有限かつ非負。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="Hz")]
    public float? LinearFrequency, AngularFrequency;
    /// @brief 位置・回転の駆動の減衰比 (無次元) と、アニメーションの目標速度に掛ける倍率 (無次元)。null なら通常の設定を引き継ぐ。有限かつ非負。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public float? LinearDampingRatio, AngularDampingRatio, TargetVelocityMultiplier;
    /// @brief 位置の駆動が出せる力の上限 [N]。null なら通常の設定を引き継ぎ、0 なら位置の駆動は止まる。有限かつ非負。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="N")]
    public float? MaxForce;
    /// @brief 回転の駆動が出せるトルクの上限 [N·m]。null なら通常の設定を引き継ぎ、0 なら回転の駆動は止まる。有限かつ非負。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="N*m")]
    public float? MaxTorque;
}

/// @note Bone は構築済みの物理骨の完全名。
public struct RagdollBodyDriveEntry
{
    /// @brief 対象の骨の名前。構築済みの物理骨の完全名。空文字や NUL を含む名前は ArgumentException。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public string Bone;
    /// @brief この骨へ上書きする駆動の設定。null の項目は通常の設定を引き継ぐ。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public RagdollBodyDrivePatch Patch;
}

/// @note Positionは剛体重心。速度はSpaceと同じ空間のm/s・rad/s。両Weightは0〜1。
public struct RagdollBodyTarget
{
    /// @brief 目標と速度を解釈する空間。既定は World。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public RagdollDriveSpace Space;
    /// @brief 目標の重心位置 [m]、速度 [m/s]、角速度 [rad/s]。Space と同じ空間で表す。既定は零。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public Vector3 Position, Velocity, AngularVelocity;
    /// @brief 目標の向き。Space と同じ空間で表す。既定は IDENTITY。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public Quaternion Rotation;
    /// @brief 位置と回転について、手動の目標をアニメーションへどれだけ混ぜるか (0 〜 1)。既定は 1。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public float PositionWeight, RotationWeight;
    /// @brief 既定値 (World 空間、零の位置と速度、IDENTITY の向き、重みは 1) で作る。
    [ApiContract(Call="any", Purity=ApiPurity.MANAGED)]
    public RagdollBodyTarget()
    { Space=RagdollDriveSpace.World; Position=Velocity=AngularVelocity=Vector3.ZERO; Rotation=Quaternion.IDENTITY; PositionWeight=RotationWeight=1; }
}
/// @brief 物理骨 1 つの重心の状態のスナップショット。ワールド座標。
public struct RagdollBodyState
{
    /// @brief Valid は状態が有効か (構築前や存在しない骨名では false)、Supported は何かに支えられているか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool Valid, Supported;
    /// @brief 質量 [kg]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public float Mass;
    /// @brief 現在の接触数。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public int ContactCount;
    /// @brief 重心の位置 [m]、速度 [m/s]、角速度 [rad/s]。ワールド座標。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public Vector3 Position, Velocity, AngularVelocity;
    /// @brief 向き。ワールド座標。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public Quaternion Rotation;
}
/// @brief 物理骨 1 つの接触 1 件。ワールド座標。
public struct RagdollBodyContact
{
    /// @brief Valid は接触が存在するか (範囲外の添字では false)、Self は同じラグドール同士の接触か (支持には数えない)、Dynamic は相手が動的な剛体か。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool Valid, Self, Dynamic;
    /// @brief 接触点 [m]、接触面の法線、相手の接触点での速度 [m/s]。ワールド座標。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public Vector3 Point, Normal, OtherVelocity;
    /// @brief めり込みの深さ [m]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public float Penetration;
    /// @brief 同じラグドールの骨との接触 (Self) なら、相手の骨名。それ以外は空。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public string OtherBone;
}
/// @note ワールド空間の観測。Marginは支持凸包の内側が正、外側が負。CapturePointは一定重心高さの近似。
public struct RagdollBalanceState
{
    /// @brief Valid は観測が有効か、HasSupport は支持面があるか、CaptureValid は捕捉点 (CapturePoint) が計算できたか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool Valid, HasSupport, CaptureValid;
    /// @brief 全体の質量 [kg]、重心と捕捉点の余裕 [m] (支持凸包の内側が正、外側が負)、重力加速度 [m/s^2]、重心の高さ [m]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public float Mass, CenterMargin, CaptureMargin, Gravity, Height;
    /// @brief 支持の判定に使った接触の数。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public int ContactCount;
    /// @brief 重心の位置 [m]、重心の速度 [m/s]、支持点 [m]、支持面の法線、支持点の速度 [m/s]、捕捉点 [m] (重心高さ一定の近似)。ワールド座標。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public Vector3 Center, Velocity, SupportPoint, SupportNormal, SupportVelocity, CapturePoint;
}
/// @brief 掴みの状態。None は掴んでいない、Holding は保持中、Released は解除された、ForceLimit は力の上限で外れた、DistanceLimit は距離の上限で外れた、TargetLost は対象を失った。
public enum RagdollGrabStatus { None, Holding, Released, ForceLimit, DistanceLimit, TargetLost }
/// @note 周波数Hz、減衰比、上限N/N·m、切断N/m、到達距離m。BreakForce/Distanceの0は切断を無効にする。
public struct RagdollGrabSettings
{
    /// @brief 掴みの設定。ばねの周波数 [Hz] (既定 8)、減衰比 (既定 1)、力の上限 [N] (既定 1000)、トルクの上限 [N·m] (既定 100)、外れる力 [N] (既定 2000)、外れる距離 [m] (既定 0.5)、届く距離 [m] (既定 0.35)。BreakForce と BreakDistance は 0 で切断を無効にする。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public float Frequency, DampingRatio, MaxForce, MaxTorque, BreakForce, BreakDistance, MaxReach;
    /// @brief 位置だけでなく回転も拘束するか。既定は false。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool ConstrainRotation;
    /// @brief 既定値で作る。
    [ApiContract(Call="any", Purity=ApiPurity.MANAGED)]
    public RagdollGrabSettings()
    { Frequency=8; DampingRatio=1; MaxForce=1000; MaxTorque=100; BreakForce=2000; BreakDistance=0.5f; MaxReach=0.35f; ConstrainRotation=false; }
}
/// @brief 掴みの現在の状態。
public struct RagdollGrabState
{
    /// @brief 掴みの状態。保持中か、解除された理由。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public RagdollGrabStatus Status;
    /// @brief 骨側の掴み点 (Anchor) と、掴み先の目標点 (Target)。ワールド座標 [m]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public Vector3 Anchor, Target;
    /// @brief 直近のサブステップで掴みが出した力 [N]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public float Force;
}
/// @brief Ragdoll の骨単位の操作 (駆動・目標・インパルス・掴み) の拡張。
public sealed partial class Ragdoll
{
    /// @brief ソルバーのサブステップ数と減衰を設定する。次の物理計算から反映される。Play の FixedUpdate 内のみ。
    /// @param substeps サブステップ数 (1 〜 64)。範囲外は ArgumentOutOfRangeException。
    /// @param linearDrag 並進の減衰 [1/s]。非負で有限。
    /// @param angularDrag 回転の減衰 [1/s]。非負で有限。
    /// @param allowRest 受動時に休止してよいか。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", ParameterUnits=new[]{"substeps=count","linearDrag=1/s","angularDrag=1/s"},
        Summary="Sets 1..64 substeps, nonnegative linear/angular damping, and supported passive rest. Changes apply on the next physical solve.",
        Failure="invalid_or_nonfinite_input_throws_without_changes")]
    public void SetSimulation(int substeps,float linearDrag,float angularDrag,bool allowRest=true)
    {
        if (substeps<1 || substeps>64) throw new System.ArgumentOutOfRangeException(nameof(substeps));
        Invoke(RagdollSelector.SET_SIMULATION,substeps|(allowRest?128:0),values:[linearDrag,angularDrag]);
    }
    static Vector3 ReadVector(NativeServiceResult r,int i)=>new(r.Value(i),r.Value(i+1),r.Value(i+2));
    /// @brief 構築済みの物理骨の名前を添字で返す。
    /// @param index 物理骨の添字。
    /// @return 骨名。添字が無効なら空文字。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Summary="Returns the built body's bone name, or empty if the index is unavailable.")]
    public string GetBodyName(int index)=>Invoke(RagdollSelector.GET_BODY_NAME,index).String;
    /// @brief 物理骨の重心のスナップショットを返す。
    /// @param bone 骨の名前。
    /// @return 状態。構築前や存在しない骨名では Valid が false。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Units="kg;m;m/s;rad/s", Coordinate="world", Summary="Returns a snapshot of the physical body's center of mass; Valid is false before construction or for missing names.")]
    public RagdollBodyState GetBodyState(string bone)
    {
        var r=Invoke(RagdollSelector.GET_BODY_STATE,text:[bone]);
        return new(){Valid=(r.Integer&1)!=0,Supported=(r.Integer&2)!=0,Mass=r.Value(0),ContactCount=(int)r.Value(1),
            Position=ReadVector(r,2),Rotation=new(r.Value(5),r.Value(6),r.Value(7),r.Value(8)),
            Velocity=ReadVector(r,9),AngularVelocity=ReadVector(r,12)};
    }
    /// @brief 物理骨の現在の接触を添字で返す。
    /// @param bone 骨の名前。
    /// @param index 接触の添字。
    /// @return 接触。範囲外では Valid が false。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Coordinate="world", Units="m;m/s", Summary="Enumerates current physical contacts; missing indices return Valid=false. Self contacts never count as support.")]
    public RagdollBodyContact GetBodyContact(string bone,int index)
    {
        var r=Invoke(RagdollSelector.GET_BODY_CONTACT,index,text:[bone]);
        return new(){Valid=(r.Integer&1)!=0,Self=(r.Integer&2)!=0,Dynamic=(r.Integer&4)!=0,Point=ReadVector(r,0),
            Normal=ReadVector(r,3),OtherVelocity=ReadVector(r,6),Penetration=r.Value(9),OtherBone=r.String};
    }
    /// @brief 骨の駆動の設定 (定義どおり、または上書き後) を読み取る。
    /// @param bone 骨の名前。
    /// @param settings 駆動の設定。
    /// @return 骨が無ければ false。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Summary="Reads authored or overridden drive settings; returns false for an unavailable body.")]
    public bool TryGetBodyDrive(string bone,out RagdollDriveSettings settings)
    {
        var r=Invoke(RagdollSelector.GET_BODY_DRIVE,text:[bone]);
        settings=new(){Enabled=(r.Integer&2)!=0,Space=(r.Integer&4)!=0?RagdollDriveSpace.World:RagdollDriveSpace.Parent,
            LinearFrequency=r.Value(0),AngularFrequency=r.Value(1),LinearDampingRatio=r.Value(2),AngularDampingRatio=r.Value(3),
            MaxForce=r.Value(4),MaxTorque=r.Value(5),TargetVelocityMultiplier=r.Value(6)};
        return (r.Integer&1)!=0;
    }
    internal const uint APPLY_DRIVE_PROFILE_SELECTOR = (uint)RagdollSelector.APPLY_DRIVE_PROFILE;
    internal const int DRIVE_PROFILE_MAX_BODIES = 128;
    internal const int DRIVE_PROFILE_ENTRY_FLOATS = 10;

    /// @brief 駆動プロファイルを一括で差し替える。省いた項目は定義の値を引き継ぎ、SetBodyDrive の上書きが優先される。空なら定義の駆動へ戻る。Play の FixedUpdate 内のみ。
    /// @param entries 骨ごとの上書き。最大 128 件。
    /// @param transitionSeconds 切り替えにかける時間 [s]。固定物理時間で進む。非負で有限。
    /// @return 重複した骨名や存在しない骨があれば、変更せず false。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", ParameterUnits=new[]{"transitionSeconds=s"},
        Summary="Atomically replaces the drive profile. Omitted settings inherit authored values, and SetBodyDrive overrides the profile. An empty profile restores authored drives. A transition advances in fixed physics time and retargets from current profile values.",
        Failure="duplicate_or_missing_body_returns_false_without_changes; invalid_input_throws_without_changes")]
    public bool ApplyDriveProfile(ReadOnlySpan<RagdollBodyDriveEntry> entries, float transitionSeconds = 0f)
    {
        if (!float.IsFinite(transitionSeconds) || transitionSeconds < 0f) throw new ArgumentOutOfRangeException(nameof(transitionSeconds));
        if (entries.Length > DRIVE_PROFILE_MAX_BODIES) throw new ArgumentOutOfRangeException(nameof(entries));
        string[] bones = new string[entries.Length];
        float[] values = new float[1 + entries.Length * DRIVE_PROFILE_ENTRY_FLOATS];
        values[0] = transitionSeconds;
        for (int index = 0; index < entries.Length; ++index)
        {
            var entry = entries[index];
            if (string.IsNullOrEmpty(entry.Bone) || entry.Bone.Contains('\0'))
                throw new ArgumentException("A drive profile entry requires a physical bone name.", nameof(entries));
            bones[index] = entry.Bone;
            var patch = entry.Patch;
            Span<float> record = values.AsSpan(1 + index * DRIVE_PROFILE_ENTRY_FLOATS, DRIVE_PROFILE_ENTRY_FLOATS);
            WriteDriveProfileField(record, 1, patch.Enabled is bool enabled ? enabled ? 1f : 0f : null);
            WriteDriveProfileField(record, 2, patch.Space is RagdollDriveSpace space ? RuntimeComponentValue.EnumValue(space) : null);
            WriteDriveProfileField(record, 3, patch.LinearFrequency);
            WriteDriveProfileField(record, 4, patch.AngularFrequency);
            WriteDriveProfileField(record, 5, patch.LinearDampingRatio);
            WriteDriveProfileField(record, 6, patch.AngularDampingRatio);
            WriteDriveProfileField(record, 7, patch.MaxForce);
            WriteDriveProfileField(record, 8, patch.MaxTorque);
            WriteDriveProfileField(record, 9, patch.TargetVelocityMultiplier);
        }
        return Invoke(RagdollSelector.APPLY_DRIVE_PROFILE, values:values, text:bones).Flag;
    }

    private static void WriteDriveProfileField(Span<float> record, int index, float? value)
    {
        if (value is not float number) return;
        if (!float.IsFinite(number) || number < 0f) throw new ArgumentOutOfRangeException(nameof(value));
        record[0] += 1 << (index - 1);
        record[index] = number;
    }

    /// @brief 重心の位置・速度の手動目標を、アニメーションへ混ぜる。有効な骨の駆動とアクティブモードが必要で、StandingGuard が最終姿勢を制限する。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param target 目標。
    /// @return 設定できたら true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Summary="Blends a manual COM pose/velocity with animation in the selected space. Requires an enabled body drive and Active mode; StandingGuard still limits the final pose. Cleared on rebuild.", Failure="invalid_input_throws_without_changes; missing_body_returns_false")]
    public bool SetBodyTarget(string bone,RagdollBodyTarget target)=>Invoke(RagdollSelector.SET_BODY_TARGET,RuntimeComponentValue.EnumValue(target.Space),
        [target.Position.X,target.Position.Y,target.Position.Z,target.Rotation.X,target.Rotation.Y,target.Rotation.Z,target.Rotation.W,
         target.Velocity.X,target.Velocity.Y,target.Velocity.Z,target.AngularVelocity.X,target.AngularVelocity.Y,target.AngularVelocity.Z,
         target.PositionWeight,target.RotationWeight],[bone]).Flag;
    /// @brief 手動の目標を消し、アニメーションの目標と設定済みの駆動空間へ戻す。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @return 骨があれば true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Summary="Restores animation targets and the configured drive space.")]
    public bool ClearBodyTarget(string bone)=>Invoke(RagdollSelector.CLEAR_BODY_TARGET,text:[bone]).Flag;
    /// @brief すべての骨の手動の目標を消す。Play の FixedUpdate 内のみ。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed")]
    public void ClearBodyTargets()=>Invoke(RagdollSelector.CLEAR_BODY_TARGETS);
    /// @brief 骨の重心へインパルスを加える。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param impulse インパルス。ワールド座標 [N·s]。
    /// @return 骨があれば true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Units="N*s", Coordinate="world")]
    public bool ApplyBodyImpulse(string bone,Vector3 impulse)=>Invoke(RagdollSelector.APPLY_BODY_IMPULSE,values:[impulse.X,impulse.Y,impulse.Z],text:[bone]).Flag;
    /// @brief 骨の指定点へインパルスを加え、並進と回転を同時に変える。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param impulse インパルス。ワールド座標 [N·s]。
    /// @param point 作用点。ワールド座標 [m]。
    /// @return 骨があれば true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Units="N*s;m", Coordinate="world")]
    public bool ApplyBodyImpulseAt(string bone,Vector3 impulse,Vector3 point)=>Invoke(RagdollSelector.APPLY_BODY_IMPULSE,1,
    /// @brief 骨へ角インパルスを加える。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param impulse 角インパルス。ワールド座標 [N·m·s]。
    /// @return 骨があれば true。
        [impulse.X,impulse.Y,impulse.Z,point.X,point.Y,point.Z],[bone]).Flag;
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Units="N*m*s", Coordinate="world")]
    public bool ApplyBodyAngularImpulse(string bone,Vector3 impulse)=>Invoke(RagdollSelector.APPLY_BODY_ANGULAR_IMPULSE,values:[impulse.X,impulse.Y,impulse.Z],text:[bone]).Flag;
    /// @brief 骨の重心へ、指定した時間だけ力を加える。呼ぶたびに加算され、時間はソルバーのサブステップ数に依存しない。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param force 力。ワールド座標 [N]。
    /// @param duration 力を加える時間 [s]。正であること。
    /// @return 骨があれば true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Units="N;s", Coordinate="world", Summary="Adds a force for positive duration seconds of simulated time. Repeated calls add forces; duration is independent of solver substeps.")]
    public bool ApplyBodyForce(string bone,Vector3 force,float duration)=>Invoke(RagdollSelector.APPLY_BODY_FORCE,values:[force.X,force.Y,force.Z,duration],text:[bone]).Flag;
    /// @brief 骨の指定点へ、指定した時間だけ力を加える。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param force 力。ワールド座標 [N]。
    /// @param point 作用点。ワールド座標 [m]。
    /// @param duration 力を加える時間 [s]。
    /// @return 骨があれば true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Units="N;m;s", Coordinate="world")]
    public bool ApplyBodyForceAt(string bone,Vector3 force,Vector3 point,float duration)=>Invoke(RagdollSelector.APPLY_BODY_FORCE,1,
    /// @brief 骨へ、指定した時間だけトルクを加える。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param torque トルク。ワールド座標 [N·m]。
    /// @param duration トルクを加える時間 [s]。
    /// @return 骨があれば true。
        [force.X,force.Y,force.Z,point.X,point.Y,point.Z,duration],[bone]).Flag;
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Units="N*m;s", Coordinate="world")]
    public bool ApplyBodyTorque(string bone,Vector3 torque,float duration)=>Invoke(RagdollSelector.APPLY_BODY_TORQUE,values:[torque.X,torque.Y,torque.Z,duration],text:[bone]).Flag;
    /// @brief 重心・支持凸包に対する余裕・重心高さ一定の捕捉点の近似を返す。バランスを取る力は自動では加えない。
    /// @param padding 支持凸包の判定に使う余白 [m]。有限かつ非負で、範囲外なら Valid が false。
    /// @param minSupportDot 接触の法線と上向き (重力の逆) との内積の下限 (0 〜 1)。これ未満の接触は支持に数えない。範囲外なら Valid が false。
    /// @return 観測結果。ワールド座標。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Units="m;kg;m/s", Coordinate="world", Summary="Reports COM, support convex hull margins and a constant-height capture point approximation; no automatic balance forces. Point/line support uses padding; airborne or zero gravity has CaptureValid=false.")]
    public RagdollBalanceState GetBalanceState(float padding=0.02f,float minSupportDot=0.5f)
    {
        var r=Invoke(RagdollSelector.GET_BALANCE_STATE,values:[padding,minSupportDot]);
        return new(){Valid=(r.Integer&1)!=0,HasSupport=(r.Integer&2)!=0,CaptureValid=(r.Integer&4)!=0,
            Mass=r.Value(0),ContactCount=(int)r.Value(1),CenterMargin=r.Value(2),CaptureMargin=r.Value(3),Gravity=r.Value(4),Height=r.Value(5),
            Center=ReadVector(r,6),Velocity=ReadVector(r,9),SupportPoint=ReadVector(r,12),SupportNormal=ReadVector(r,15),
            SupportVelocity=ReadVector(r,18),CapturePoint=ReadVector(r,21)};
    }
    static float[] GrabValues(Vector3 point,RagdollGrabSettings s)=>[point.X,point.Y,point.Z,s.Frequency,s.DampingRatio,s.MaxForce,s.MaxTorque,s.BreakForce,s.BreakDistance,s.MaxReach];
    /// @brief 骨でワールド上の固定点を掴む。骨ごとに独立して掴める。失敗時は以前の掴みを保つ。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param point 掴む点。ワールド座標 [m]。
    /// @param settings 掴みの設定。力の上限は正の有限値であること。
    /// @return 掴めたら true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Coordinate="world", ParameterUnits=new[]{"point=m"}, Summary="Grips a fixed world point independently for each bone. Positive finite force caps; preserves previous grip on failed reach or missing body. Passive keeps grips.")]
    public bool GrabWorld(string bone,Vector3 point,RagdollGrabSettings settings)=>Invoke(RagdollSelector.GRAB_WORLD,settings.ConstrainRotation?1:0,GrabValues(point,settings),[bone]).Flag;
    /// @brief 骨で現在のシーンの RigidBody を掴む。互いに逆向きの等しいインパルスを加える。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @param target 掴む RigidBody。null は ArgumentNullException。
    /// @param point 掴む点。ワールド座標 [m]。
    /// @param settings 掴みの設定。
    /// @return 掴めたら true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed", Coordinate="world", Lifetime="exact_current_scene_component", Summary="Grips a current scene RigidBody with equal opposite impulses. Owner contacts of dynamic held bodies resume after the last grip releases and all shapes separate by 2 cm; static supports and other world contacts remain. Removal releases with TargetLost; rebuilding or stopping the owning ragdoll releases all grips.")]
    public bool GrabBody(string bone,RigidBody target,Vector3 point,RagdollGrabSettings settings)
    {
        ArgumentNullException.ThrowIfNull(target);
        return Invoke(RagdollSelector.GRAB_BODY,settings.ConstrainRotation?1:0,GrabValues(point,settings),
            [bone,target.LifetimeToken.ToString(CultureInfo.InvariantCulture)],target.GameObject).Flag;
    }
    /// @brief 骨の掴みを解除する。Play の FixedUpdate 内のみ。
    /// @param bone 骨の名前。
    /// @return 解除できたら true。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed")]
    public bool ReleaseGrab(string bone)=>Invoke(RagdollSelector.RELEASE_GRAB,text:[bone]).Flag;
    /// @brief すべての掴みを解除する。Play の FixedUpdate 内のみ。
    [ApiContract(RunModes=new[]{"Play"}, Call="fixed")]
    public void ReleaseAllGrabs()=>Invoke(RagdollSelector.RELEASE_ALL_GRABS);
    /// @brief 骨の掴みの状態 (保持中か解除された理由、現在の掴み点、直近の力) を返す。
    /// @param bone 骨の名前。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Coordinate="world", Units="m;N", Summary="Returns holding/release reason, current anchors and the last substep force.")]
    public RagdollGrabState GetGrabState(string bone)
    {
        var r=Invoke(RagdollSelector.GET_GRAB_STATE,text:[bone]);
        return new(){Status=(RagdollGrabStatus)r.Int32,Anchor=ReadVector(r,0),Target=ReadVector(r,3),Force=r.Value(6)};
    }
}
/// @brief RagdollBalanceState から、バランスを取るための加速度を計算する補助。
public static class RagdollBalanceUtility
{
    /// @note 支持面内の有限PD加速度だけを計算する。接地・重力補償・適用部位・出力配分は呼出側が決める。
    [ApiContract(Call="any", Purity=ApiPurity.MANAGED, Units="m/s^2", Coordinate="world", Summary="Computes bounded planar PD acceleration relative to the moving support. Returns zero without support; does not apply forces.")]
    public static Vector3 ComputeAcceleration(RagdollBalanceState state,Vector3 desiredPoint,float frequency=2,float dampingRatio=1,float maxAcceleration=20)
    {
        if(!desiredPoint.IsFinite||!float.IsFinite(frequency)||frequency<0||!float.IsFinite(dampingRatio)||dampingRatio<0
            ||!float.IsFinite(maxAcceleration)||maxAcceleration<0)throw new ArgumentOutOfRangeException(nameof(frequency));
        if(!state.Valid||!state.HasSupport)return Vector3.ZERO;
        if(!state.Center.IsFinite||!state.Velocity.IsFinite||!state.SupportVelocity.IsFinite||!state.SupportNormal.IsFinite)
            throw new ArgumentOutOfRangeException(nameof(state));
        // floatの有限入力でも差分・周波数二乗はoverflowし得るため、上限制限までdoubleで評価する。
        double nx=state.SupportNormal.X,ny=state.SupportNormal.Y,nz=state.SupportNormal.Z;
        double norm=Math.Sqrt(nx*nx+ny*ny+nz*nz);
        if(norm<1e-8){nx=0;ny=1;nz=0;}else{nx/=norm;ny/=norm;nz/=norm;}
        double ex=(double)desiredPoint.X-state.Center.X,ey=(double)desiredPoint.Y-state.Center.Y,ez=(double)desiredPoint.Z-state.Center.Z;
        double vx=(double)state.Velocity.X-state.SupportVelocity.X,vy=(double)state.Velocity.Y-state.SupportVelocity.Y,vz=(double)state.Velocity.Z-state.SupportVelocity.Z;
        double normalError=ex*nx+ey*ny+ez*nz,normalSpeed=vx*nx+vy*ny+vz*nz;
        double omega=2*Math.PI*frequency,k=omega*omega,damping=2*dampingRatio*omega;
        double ax=(ex-nx*normalError)*k-(vx-nx*normalSpeed)*damping;
        double ay=(ey-ny*normalError)*k-(vy-ny*normalSpeed)*damping;
        double az=(ez-nz*normalError)*k-(vz-nz*normalSpeed)*damping;
        double length=Math.Sqrt(ax*ax+ay*ay+az*az),scale=length>maxAcceleration ? maxAcceleration/length : 1;
        return new((float)(ax*scale),(float)(ay*scale),(float)(az*scale));
    }
}
