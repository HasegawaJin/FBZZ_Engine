/// @file    Physics.cs
/// @brief   現在の callback で検証する剛体 facade と自作物理のワールド検索。
/// @author  Hasegawa Jin
/// @date    2026-10-04
using System;

namespace Fbzz;

/// @note 取得時の剛体 birth token を保持し、除去・再追加で旧参照を復活させない。
/// @note 状態変更は Play の FixedUpdate のみ。失敗は例外で通知し、native の状態を部分変更しない。
public sealed class RigidBody : Component, IEquatable<RigidBody>
{
    internal RigidBody(GameObject owner, ulong lifetimeToken = 0)
    { m_owner = owner; LifetimeToken = lifetimeToken != 0 ? lifetimeToken : NativeComponentFactory.CaptureLifetime(owner, 1); }
    internal ulong LifetimeToken { get; }
    readonly GameObject m_owner;
    /// @brief 取得時の寿命 token と所有オブジェクトが同じ RigidBody 参照か比較する。
    /// @param other 比較先。
    /// @return 同じ参照なら true。
    public bool Equals(RigidBody? other) => other is not null && LifetimeToken == other.LifetimeToken && m_owner.Equals(other.m_owner);
    /// @brief object との比較。RigidBody なら Equals(RigidBody) と同じ。
    /// @param other 比較先。
    /// @return 同じ参照なら true。
    public override bool Equals(object? other) => other is RigidBody body && Equals(body);
    /// @brief 所有オブジェクトと寿命 token から求めるハッシュ値。Equals と整合する。
    public override int GetHashCode() => HashCode.Combine(m_owner, 1U, LifetimeToken);
    /// @brief この RigidBody を持つ GameObject。
    public override GameObject GameObject => m_owner;
    /// @brief この参照が指す RigidBody がまだ生きているか。別シーンの参照や、除去・付け直しで寿命 token が変わった参照は false。
    public override bool IsAlive
    {
        get
        {
            ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
            return m_owner.SceneLifetime == scope.SceneLifetime && LifetimeToken != 0
                && scope.Bridge.ReadComponentLifetime(scope, m_owner.ObjectId, 1) == LifetimeToken;
        }
    }

    /// @note ワールド空間 [m/s]。固定された軸の速度は native と同じく零になる。
    [ApiContract(Write = "fixed", Units = "m/s", Coordinate = "world_physics_pose")]
    public Vector3 Velocity
   {
        get => ReadVector(PhysicsBodyValue.VELOCITY);
        set => WriteVector(PhysicsBodyValue.VELOCITY, value);
    }
    /// @note ワールド空間の回転軸 × 角速度 [rad/s]。
    [ApiContract(Write = "fixed", Units = "rad/s", Coordinate = "world_physics_pose")]
    public Vector3 AngularVelocity
   {
        get => ReadVector(PhysicsBodyValue.ANGULAR_VELOCITY);
        set => WriteVector(PhysicsBodyValue.ANGULAR_VELOCITY, value);
    }
    /// @note 物理の確定位置 [m]。描画補間された Transform.WorldPosition と異なる場合がある。
    [ApiContract(Units = "m", Coordinate = "world_physics_pose")]
    public Vector3 Position => ReadVector(PhysicsBodyValue.POSITION);
    /// @note 有限かつ非負 [kg]。零は無限質量。正値は逆数も有限でなければ拒否する。
    [ApiContract(Write = "fixed", Units = "kg", Coordinate = "not_applicable", Failure = "finite_nonnegative_mass_required; zero_is_infinite_mass; positive_inverse_must_be_finite")]
    public float Mass
   {
        get => ReadScalar(PhysicsBodyValue.MASS);
        set
        {
            if (!float.IsFinite(value) || value < 0f || (value > 0f && !float.IsFinite(1f / value)))
                throw new ArgumentOutOfRangeException(nameof(value));
            WriteScalar(PhysicsBodyValue.MASS, value);
        }
    }
    /// @note ワールド重力に掛ける有限の倍率。負値は重力方向を反転する。
    [ApiContract(Write = "fixed")]
    public float GravityScale
    {
        get => ReadScalar(PhysicsBodyValue.GRAVITY_SCALE);
        set { ValidateFinite(value); WriteScalar(PhysicsBodyValue.GRAVITY_SCALE, value); }
    }
    /// @brief 静的 (動かない) 剛体か。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool IsStatic
    {
        get => ReadFlag(PhysicsBodyValue.IS_STATIC);
        set
        {
            ScriptExecutionScope scope = RequireMutationScope();
            scope.Bridge.WritePhysicsFlag(scope, m_owner.ObjectId, (uint)PhysicsBodyValue.IS_STATIC, value);
        }
    }
    /// @brief 休止中か。AddForce や WakeUp で復帰する。
    public bool IsSleeping => ReadFlag(PhysicsBodyValue.IS_SLEEPING);
    /// @brief 剛体が物理に参加しているか。読み取り専用。
    public bool Enabled => ReadFlag(PhysicsBodyValue.ENABLED);
    /// @note ワールド空間の単位回転。変更は FixedUpdate 内で子孫の Transform と同時に反映する。
    [ApiContract(Write = "fixed", Units = "unitless_quaternion_xyzw", Coordinate = "world_physics_pose")]
    public Quaternion Rotation
   {
        get => Extended(153, true).Quaternion;
        set
        {
            float length = value.Length;
            if (!value.IsFinite || !float.IsFinite(length) || MathF.Abs(length) < Mathf.EPSILON)
                throw new ArgumentOutOfRangeException(nameof(value));
            Extended(154, false, [value.X, value.Y, value.Z, value.W]);
        }
    }
    /// @brief 並進速度の減衰率 [1/s]。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float LinearDrag { get => ReadScalar(PhysicsBodyValue.LINEAR_DRAG); set { ValidateNonNegative(value); WriteScalar(PhysicsBodyValue.LINEAR_DRAG, value); } }
    /// @brief 角速度の減衰率 [1/s]。有限かつ非負で、LinearDrag とは独立。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float AngularDrag { get => ReadScalar(PhysicsBodyValue.ANGULAR_DRAG); set { ValidateNonNegative(value); WriteScalar(PhysicsBodyValue.ANGULAR_DRAG, value); } }
    /// @note 自作 CCD は SphereCollider を持つ高速物体の TOI を扱う。
    [ApiContract(Write = "fixed")]
    public bool UseCCD { get => ReadFlag(PhysicsBodyValue.USE_CCD); set => WriteFlag(PhysicsBodyValue.USE_CCD, value); }
    /// @brief 連続衝突判定 (CCD) に使う代表半径 [m]。SphereCollider の半径に合わせる。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float CCDRadius { get => ReadScalar(PhysicsBodyValue.CCD_RADIUS); set { ValidateNonNegative(value); WriteScalar(PhysicsBodyValue.CCD_RADIUS, value); } }
    /// @brief 重力の影響を受けるか。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool UseGravity { get => ReadFlag(PhysicsBodyValue.USE_GRAVITY); set => WriteFlag(PhysicsBodyValue.USE_GRAVITY, value); }
    /// @brief 低速の状態が続いたとき、剛体を休止してよいか。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool AllowSleeping { get => ReadFlag(PhysicsBodyValue.ALLOW_SLEEPING); set => WriteFlag(PhysicsBodyValue.ALLOW_SLEEPING, value); }
    /// @note 個体の時計倍率 [0,8]。
    [ApiContract(Write = "fixed")]
    public float LocalTimeScale
    {
        get => ReadScalar(PhysicsBodyValue.LOCAL_TIME_SCALE);
        set { if (!float.IsFinite(value) || value < 0f || value > 8f) throw new ArgumentOutOfRangeException(nameof(value)); WriteScalar(PhysicsBodyValue.LOCAL_TIME_SCALE, value); }
    }
    /// @note 風・水流との結合係数 [1/s]。零は影響を受けない。
    [ApiContract(Write = "fixed")]
    public float FlowCoupling { get => ReadScalar(PhysicsBodyValue.FLOW_COUPLING); set { ValidateNonNegative(value); WriteScalar(PhysicsBodyValue.FLOW_COUPLING, value); } }

    /// @note ワールド空間の力 [N]。次の物理積分まで蓄積し、sleep を解除する。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "force=N" }, ParameterCoordinates = new[] { "force=world" })]
    public void AddForce(Vector3 force) => Command(PhysicsBodyCommand.FORCE, force);
    /// @note ワールド空間のインパルス [N·s]。速度へ即時反映する。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "impulse=N*s" }, ParameterCoordinates = new[] { "impulse=world" })]
    public void AddImpulse(Vector3 impulse) => Command(PhysicsBodyCommand.IMPULSE, impulse);
    /// @note ワールド空間のトルク [N·m]。次の物理積分まで蓄積する。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "torque=N*m" }, ParameterCoordinates = new[] { "torque=world" })]
    public void AddTorque(Vector3 torque) => Command(PhysicsBodyCommand.TORQUE, torque);
    /// @brief 角運動量へインパルスを加え、角速度へ即時反映する。FixedUpdate 内のみ。
    /// @param impulse ワールド空間のインパルス。有限であること。
    [ApiContract(Call = "fixed")]
    public void AddAngularImpulse(Vector3 impulse) => Command(PhysicsBodyCommand.ANGULAR_IMPULSE, impulse);
    /// @note impulse はワールド空間 [N·s]、worldPoint は [m]。並進と回転を同時に変える。
    [ApiContract(Call = "fixed")]
    public void AddImpulseAtPoint(Vector3 impulse, Vector3 worldPoint)
    {
        ValidateFinite(impulse); ValidateFinite(worldPoint);
        ScriptExecutionScope scope = RequireMutationScope();
        scope.Bridge.PhysicsBodyCommand(scope, m_owner.ObjectId, (uint)PhysicsBodyCommand.POINT_IMPULSE, impulse, worldPoint, 0);
    }
    /// @note worldPoint はワールド空間 [m]。重心からの距離に応じてトルクも加える。
    [ApiContract(Call = "fixed")]
    public void AddForceAtPoint(Vector3 force, Vector3 worldPoint)
    {
        ValidateFinite(force); ValidateFinite(worldPoint);
        ScriptExecutionScope scope = RequireMutationScope();
        scope.Bridge.PhysicsBodyCommand(scope, m_owner.ObjectId, (uint)PhysicsBodyCommand.FORCE_AT_POINT, force, worldPoint, 0);
    }
    /// @brief 休止中の剛体を起こす。FixedUpdate 内のみ。
    [ApiContract(Call = "fixed")]
    public void WakeUp() => Command(PhysicsBodyCommand.WAKE, Vector3.ZERO);
    /// @brief 剛体を休止させる。FixedUpdate 内のみ。
    [ApiContract(Call = "fixed")]
    public void Sleep() => Command(PhysicsBodyCommand.SLEEP, Vector3.ZERO);
    /// @brief 軸ごとに位置の移動を固定する。FixedUpdate 内のみ。
    /// @param x X 軸を固定するなら true。
    /// @param y Y 軸を固定するなら true。
    /// @param z Z 軸を固定するなら true。
    [ApiContract(Call = "fixed")]
    public void SetFreezePosition(bool x, bool y, bool z) => Freeze(PhysicsBodyCommand.FREEZE_POSITION, x, y, z);
    /// @brief 軸ごとに回転を固定する。FixedUpdate 内のみ。
    /// @param x X 軸まわりを固定するなら true。
    /// @param y Y 軸まわりを固定するなら true。
    /// @param z Z 軸まわりを固定するなら true。
    [ApiContract(Call = "fixed")]
    public void SetFreezeRotation(bool x, bool y, bool z) => Freeze(PhysicsBodyCommand.FREEZE_ROTATION, x, y, z);
    /// @note ワールド位置 [m] を物理と子孫の Transform へ即時反映し、速度・ローカル回転・拡縮を保持する。
    /// @note 位置の固定軸は元の位置を保つ。親の零スケールで物理位置を表せない場合は全体を拒否する。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "worldPosition=m" }, ParameterCoordinates = new[] { "worldPosition=world" })]
    public void Teleport(Vector3 worldPosition) => Command(PhysicsBodyCommand.TELEPORT, worldPosition);

    ScriptExecutionScope RequireScope()
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (m_owner.SceneLifetime != scope.SceneLifetime)
            throw new InvalidOperationException("The rigid body belongs to another scene.");
        if (LifetimeToken == 0 || scope.Bridge.ReadComponentLifetime(scope, m_owner.ObjectId, 1) != LifetimeToken)
            throw new InvalidOperationException("The rigid body lifetime has expired; obtain a new reference explicitly.");
        return scope;
    }
    ScriptExecutionScope RequireMutationScope()
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (scope.Callback != ScriptCallback.FIXED_UPDATE)
            throw new InvalidOperationException("Rigid body changes require FixedUpdate in Play.");
        return RequireScope();
    }
    Vector3 ReadVector(PhysicsBodyValue selector)
    { ScriptExecutionScope scope = RequireScope(); return scope.Bridge.ReadPhysicsVector(scope, m_owner.ObjectId, (uint)selector); }
    float ReadScalar(PhysicsBodyValue selector)
    { ScriptExecutionScope scope = RequireScope(); return scope.Bridge.ReadPhysicsScalar(scope, m_owner.ObjectId, (uint)selector); }
    bool ReadFlag(PhysicsBodyValue selector)
    { ScriptExecutionScope scope = RequireScope(); return scope.Bridge.ReadPhysicsFlag(scope, m_owner.ObjectId, (uint)selector); }
    void WriteVector(PhysicsBodyValue selector, Vector3 value)
    { ValidateFinite(value); ScriptExecutionScope scope = RequireMutationScope(); scope.Bridge.WritePhysicsVector(scope, m_owner.ObjectId, (uint)selector, value); }
    void WriteScalar(PhysicsBodyValue selector, float value)
    { ScriptExecutionScope scope = RequireMutationScope(); scope.Bridge.WritePhysicsScalar(scope, m_owner.ObjectId, (uint)selector, value); }
    void WriteFlag(PhysicsBodyValue selector, bool value)
    { ScriptExecutionScope scope = RequireMutationScope(); scope.Bridge.WritePhysicsFlag(scope, m_owner.ObjectId, (uint)selector, value); }
    NativeServiceResult Extended(uint operation, bool readOnly, ReadOnlySpan<float> values = default)
    {
        ScriptExecutionScope scope = readOnly ? RequireScope() : RequireMutationScope();
        return scope.Bridge.InvokeService(scope, m_owner.ObjectId, operation, 0, 0, values, [], null, readOnly);
    }
    void Command(PhysicsBodyCommand command, Vector3 value)
    { ValidateFinite(value); ScriptExecutionScope scope = RequireMutationScope(); scope.Bridge.PhysicsBodyCommand(scope, m_owner.ObjectId, (uint)command, value, Vector3.ZERO, 0); }
    void Freeze(PhysicsBodyCommand command, bool x, bool y, bool z)
    {
        uint axes = (x ? 1u : 0u) | (y ? 2u : 0u) | (z ? 4u : 0u);
        ScriptExecutionScope scope = RequireMutationScope();
        scope.Bridge.PhysicsBodyCommand(scope, m_owner.ObjectId, (uint)command, Vector3.ZERO, Vector3.ZERO, axes);
    }
    static void ValidateFinite(Vector3 value)
    { if (!value.IsFinite) throw new ArgumentOutOfRangeException(nameof(value)); }
    static void ValidateFinite(float value)
    { if (!float.IsFinite(value)) throw new ArgumentOutOfRangeException(nameof(value)); }
    static void ValidateNonNegative(float value)
    { if (!float.IsFinite(value) || value < 0f) throw new ArgumentOutOfRangeException(nameof(value)); }
}

/// @note 現在の Collider Component を見る facade。設定の変更は Play の FixedUpdate 内に限る。
public abstract class Collider : NativeComponent
{
    internal Collider(GameObject owner, uint kind, ulong lifetimeToken = 0) : base(owner, kind, lifetimeToken) { m_kind = kind; }
    readonly uint m_kind;
    /// @brief Collider のプロパティ番号を指定して native から読み取る。
    /// @param property プロパティ番号。
    /// @return native 側の応答。
    protected NativeServiceResult Read(uint property) => Invoke(150, property, true, m_kind);
    /// @brief Collider のプロパティ番号を指定して native へ書き込む。FixedUpdate 以外では InvalidOperationException。
    /// @param property プロパティ番号。
    /// @param values 数値引数。
    /// @param text 文字列引数。
    protected void Write(uint property, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
    {
        if (ScriptApiRuntime.RequireScope().Callback != ScriptCallback.FIXED_UPDATE) throw new InvalidOperationException("Collider changes require FixedUpdate in Play.");
        Invoke(151, property, false, m_kind, values, text);
    }
    /// @brief Collider のコマンド番号を指定して native へ命令を送る。FixedUpdate 以外では InvalidOperationException。
    /// @param command コマンド番号。
    /// @param values 数値引数。
    /// @param text 文字列引数。
    /// @return native 側の応答。
    protected NativeServiceResult Command(uint command, ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
    {
        if (ScriptApiRuntime.RequireScope().Callback != ScriptCallback.FIXED_UPDATE) throw new InvalidOperationException("Collider changes require FixedUpdate in Play.");
        return Invoke(152, command, false, m_kind, values, text);
    }
    /// @brief Collider が物理に参加するか。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool Enabled { get => Read(0).Flag; set => Write(0, [value ? 1f : 0f]); }
    /// @brief true ならトリガー (通過できて、重なりだけを通知する)。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool IsTrigger { get => Read(1).Flag; set => Write(1, [value ? 1f : 0f]); }
    /// @note GameObject のローカル空間の中心 [m]。
    [ApiContract(Write = "fixed")]
    public Vector3 Center { get => Read(2).Vector3; set => Write(2, [value.X, value.Y, value.Z]); }
    /// @brief 静止摩擦係数。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float StaticFriction { get => Read(4).Scalar; set { NonNegative(value); Write(4, [value]); } }
    /// @brief 動摩擦係数。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float DynamicFriction { get => Read(5).Scalar; set { NonNegative(value); Write(5, [value]); } }
    /// @brief 反発係数。0 〜 1 の範囲外は ArgumentOutOfRangeException。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float Restitution { get => Read(6).Scalar; set { if (value < 0f || value > 1f) throw new ArgumentOutOfRangeException(nameof(value)); Write(6, [value]); } }
    /// @brief 密度。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float Density { get => Read(7).Scalar; set { NonNegative(value); Write(7, [value]); } }
    /// @note .physmat 参照。空で解除する。個別物性の変更では共有参照を解除して inline 値に切り替える。
    [ApiContract(Write = "fixed")]
    public string PhysicsMaterial { get => Read(8).String; set { ArgumentNullException.ThrowIfNull(value); Write(8, text: [value]); } }
    /// @brief 同じオブジェクトに剛体が無いとき、最も近い祖先の剛体へこの形状を属させるか。同じ剛体に属する形状同士は衝突しない。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool AttachToParentBody { get => Read(9).Flag; set => Write(9, [value ? 1f : 0f]); }
    /// @brief 接触する 2 つの形状の反発係数を合成する方式。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public PhysicsMaterialCombine RestitutionCombine { get => (PhysicsMaterialCombine)Read(11).Int32; set { ValidateCombine(value); Write(11, [(uint)value]); } }
    /// @brief 接触する 2 つの形状の摩擦係数を合成する方式。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public PhysicsMaterialCombine FrictionCombine { get => (PhysicsMaterialCombine)Read(12).Int32; set { ValidateCombine(value); Write(12, [(uint)value]); } }
    /// @brief 名前で指定した物理マテリアルのプリセットを適用する。FixedUpdate 内のみ。
    /// @param name プリセット名。
    /// @return 適用できたら true。
    [ApiContract(Call = "fixed")]
    public bool ApplyPhysicsMaterialPreset(string name) => Command(0, text: [name]).Flag;
    /// @note 同じ GameObject の全プリミティブを合算した world AABB。無効な形状も含む。
    [ApiContract(Call = "read", ParameterUnits = new[] { "min=m", "max=m" }, ParameterCoordinates = new[] { "min=world", "max=world" }, Summary = "Reads the combined world AABB of this GameObject primitive colliders, including disabled shapes.", Returns = "True when primitive world bounds are available; false sets both outputs to zero.", Failure = "false_sets_min_max_to_zero_when_no_primitive_bounds; invalid_scope_lifetime_or_missing_component_throws")]
    public bool TryGetWorldBounds(out Vector3 min, out Vector3 max)
    {
        NativeServiceResult result = Read(10);
        if (!result.Flag) { min = default; max = default; return false; }
        if (result.ValueCount != 6) throw new InvalidOperationException("Invalid Collider bounds.");
        min = new(result.Value(0), result.Value(1), result.Value(2)); max = new(result.Value(3), result.Value(4), result.Value(5)); return true;
    }
    /// @brief 値が有限かつ非負であることを検査する。
    /// @param value 検査する値。違反なら ArgumentOutOfRangeException。
    protected static void NonNegative(float value)
    { if (!float.IsFinite(value) || value < 0f) throw new ArgumentOutOfRangeException(nameof(value)); }

    private protected void WriteBoxSize(Vector3 value)
    {
        if (!value.IsFinite || value.X <= 0f || value.Y <= 0f || value.Z <= 0f)
            throw new ArgumentOutOfRangeException(nameof(value));
        Write(3, [value.X, value.Y, value.Z]);
    }

    private protected void WriteRadiusAndHalfHeight(float radius, float halfHeight)
    {
        NonNegative(radius);
        NonNegative(halfHeight);
        Write(3, [radius, halfHeight]);
    }

    static void ValidateCombine(PhysicsMaterialCombine value)
    { if ((uint)value > 4) throw new ArgumentOutOfRangeException(nameof(value)); }
}

/// @brief 直方体の Collider。
public sealed class BoxCollider : Collider
{
    internal BoxCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 2, lifetimeToken) { }
    /// @note ローカル全寸法 [m]。各成分は有限かつ正数。
    [ApiContract(Write = "fixed")]
    public Vector3 Size
    {
        get => Read(3).Vector3;
        set => WriteBoxSize(value);
    }
}

/// @brief 球の Collider。
public sealed class SphereCollider : Collider
{
    internal SphereCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 3, lifetimeToken) { }
    /// @brief 球の半径 [m]。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float Radius { get => Read(3).Scalar; set { NonNegative(value); Write(3, [value]); } }
}

/// @brief カプセルの Collider。
public sealed class CapsuleCollider : Collider
{
    internal CapsuleCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 4, lifetimeToken) { }
    /// @brief カプセルの半径 [m]。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float Radius { get => Read(3).Value(0); set => SetShape(value, HalfHeight); }
    /// @brief カプセルの中心から端の球の中心までの軸方向の距離 [m] (ローカル)。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float HalfHeight { get => Read(3).Value(1); set => SetShape(Radius, value); }
    /// @brief 半径と半高さをまとめて設定する。FixedUpdate 内のみ。
    /// @param radius 半径 [m]。有限かつ非負。
    /// @param halfHeight 中心から端の球の中心までの軸方向の距離 [m]。有限かつ非負。
    [ApiContract(Call = "fixed")]
    public void SetShape(float radius, float halfHeight) => WriteRadiusAndHalfHeight(radius, halfHeight);
}

/// @brief 接触する 2 つの形状の物性値の合成方式。AVERAGE は平均、GEOMETRIC_MEAN は幾何平均、MINIMUM は小さい方、MULTIPLY は積、MAXIMUM は大きい方。
public enum PhysicsMaterialCombine : uint { AVERAGE = 0, GEOMETRIC_MEAN = 1, MINIMUM = 2, MULTIPLY = 3, MAXIMUM = 4 }
/// @brief 円柱の Collider。
public sealed class CylinderCollider : Collider
{
    internal CylinderCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 15, lifetimeToken) { }
    /// @brief 円柱の半径 [m]。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float Radius { get => Read(3).Value(0); set => SetShape(value, HalfHeight); }
    /// @brief 円柱の中心から端面までの軸方向の距離 [m] (ローカル)。有限かつ非負。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public float HalfHeight { get => Read(3).Value(1); set => SetShape(Radius, value); }
    /// @brief 半径と半高さをまとめて設定する。FixedUpdate 内のみ。
    /// @param radius 半径 [m]。有限かつ非負。
    /// @param halfHeight 中心から端面までの軸方向の距離 [m]。有限かつ非負。
    [ApiContract(Call = "fixed")]
    public void SetShape(float radius, float halfHeight) => WriteRadiusAndHalfHeight(radius, halfHeight);
}
/// @brief 軸平行の直方体 (回転しない) の Collider。
public sealed class AabbCollider : Collider
{
    internal AabbCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 16, lifetimeToken) { }
    /// @brief 軸平行直方体のローカル全寸法 [m]。各成分は有限かつ正数。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public Vector3 Size
    {
        get => Read(3).Vector3;
        set => WriteBoxSize(value);
    }
}
/// @note Mesh 変更は次回の PhysicsSystem 同期で自作 mesh collider を構築する。
public class MeshCollider : Collider
{
    internal MeshCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 17, lifetimeToken) { }
    internal MeshCollider(GameObject owner, uint kind, ulong lifetimeToken = 0) : base(owner, kind, lifetimeToken) { }
    /// @brief 形状に使っているメッシュのアセットパス。
    public string MeshPath => Read(13).String;
    /// @brief モデル内で使っているメッシュの番号。
    public int MeshIndex => Read(14).Int32;
    /// @brief Transform の拡縮を形状へ反映するか。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool UseTransformScale { get => Read(15).Flag; set => Write(15, [value ? 1f : 0f]); }
    /// @brief 形状に使うメッシュを差し替える。次回の物理同期で形状を作り直す。FixedUpdate 内のみ。
    /// @param path メッシュを含むモデルのアセットパス。
    /// @param meshIndex モデル内のメッシュ番号。負値は ArgumentOutOfRangeException。
    [ApiContract(Call = "fixed")]
    public void SetMesh(string path, int meshIndex = 0)
    { if (meshIndex < 0) throw new ArgumentOutOfRangeException(nameof(meshIndex)); Command(1, text: [path, meshIndex.ToString(System.Globalization.CultureInfo.InvariantCulture)]); }
}
/// @brief メッシュの凸包を形状にする Collider。
public sealed class ConvexHullCollider : MeshCollider { internal ConvexHullCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 18, lifetimeToken) { } }
/// @note 同じ GameObject の Terrain データから PhysicsSystem が構築する。
public sealed class TerrainCollider : Collider { internal TerrainCollider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 19, lifetimeToken) { } }

/// @note レイキャスト式の車輪。内蔵支持力を無効にしても、独自車両ソルバーから接地を照会できる。
public sealed class WheelCollider : NativeComponent
{
    const uint KIND = (uint)NativeComponentKind.WHEEL_COLLIDER;
    const uint READ = 150;
    const uint WRITE = 151;
    const uint ENABLED = 0;
    const uint CONFIGURATION = 1;

    internal WheelCollider(GameObject owner, ulong lifetimeToken) : base(owner, KIND, lifetimeToken) { }

    /// @brief 車輪が接地の問い合わせに応じるか。書き込みは Play の FixedUpdate 内のみ。
    [ApiContract(Write = "fixed")]
    public bool Enabled
    {
        get => Invoke(READ, ENABLED, true, KIND).Flag;
        set => Invoke(WRITE, ENABLED, false, KIND, [value ? 1f : 0f]);
    }

    /// @note 寸法はメートル。車体への内蔵支持力を有効にするなら、最大圧縮時のハブ位置に取り付ける。
    /// @brief 車輪の寸法と、native のソルバーが懸架の支持力を適用するかを設定する。FixedUpdate 内のみ。
    /// @param radius 車輪の半径 [m]。
    /// @param width 車輪の幅 [m]。
    /// @param suspensionTravel サスペンションの可動量 [m]。
    /// @param simulateSuspension true なら native が車体へ支持力を加える。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "radius=m", "width=m", "suspensionTravel=m" },
        Summary = "Configures wheel dimensions and whether the native solver applies suspension force.")]
    public void Configure(float radius, float width, float suspensionTravel, bool simulateSuspension)
        => Invoke(WRITE, CONFIGURATION, false, KIND, [radius, width, suspensionTravel, simulateSuspension ? 1f : 0f]);

    /// @note 呼び出し元が計算した、最大圧縮時のハブ位置と伸長方向で接地を調べる。車輪の Transform は参照しない。
    /// @brief 与えたハブ位置から車輪の半径 + 可動量だけ下向きに調べ、最も近い接地点を返す。
    /// @param origin 最大圧縮時のハブ位置。ワールド座標 [m]。
    /// @param direction 伸長方向。ワールド座標。
    /// @param options レイヤーマスクなどの検索条件。
    /// @param hit 接地点。接地していなければ既定値。
    /// @return 接地していれば true。無効・範囲外・非接地の車輪は false。
    [ApiContract(Call = "read", ParameterUnits = new[] { "origin=m" },
        ParameterCoordinates = new[] { "origin=world", "direction=world", "hit=world" },
        Summary = "Casts the wheel from the supplied hub pose for its radius plus suspension travel.",
        Returns = "True for the nearest hit. A disabled, inactive, out-of-range or ungrounded wheel returns false and a default hit.",
        Failure = "false_sets_hit_to_default_when_no_contact; invalid_scope_options_or_expired_component_throws")]
    public bool TryGetContact(Vector3 origin, Vector3 direction, PhysicsQueryOptions options, out RaycastHit hit)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (GameObject.SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The WheelCollider belongs to another scene.");
        if (!origin.IsFinite) throw new ArgumentOutOfRangeException(nameof(origin));
        if (!direction.IsFinite) throw new ArgumentOutOfRangeException(nameof(direction));
        return scope.Bridge.WheelContact(scope, GameObject.ObjectId, LifetimeToken, origin, direction, options, out hit);
    }
}

/// @brief 物理検索でトリガー Collider をどう扱うか。INCLUDE は含める、IGNORE は無視する、ONLY はトリガーだけ。
public enum QueryTriggerMode : uint { INCLUDE = 0, IGNORE = 1, ONLY = 2 }

/// @note マスクは対象 GameObject の Layer に対して評価する。既定は全 Layer・Trigger 含む・除外なし。
public readonly struct PhysicsQueryOptions
{
    /// @brief 検索条件を作る。
    /// @param layerMask 対象にするレイヤーのビットマスク。既定は全レイヤー。
    /// @param triggers トリガー Collider の扱い。
    /// @param ignore 検索から除外する GameObject。
    public PhysicsQueryOptions(uint layerMask = uint.MaxValue, QueryTriggerMode triggers = QueryTriggerMode.INCLUDE, GameObject? ignore = null)
    { LayerMask = layerMask; Triggers = triggers; Ignore = ignore; m_initialized = true; }
    readonly bool m_initialized;
    /// @brief 対象にするレイヤーのビットマスク。
    public uint LayerMask { get; }
    /// @brief トリガー Collider の扱い。
    public QueryTriggerMode Triggers { get; }
    /// @brief 検索から除外する GameObject。無ければ null。
    public GameObject? Ignore { get; }
    internal uint EffectiveLayerMask => m_initialized ? LayerMask : uint.MaxValue;
}

/// @note 位置・法線はワールド空間、Distance は原点からの距離 [m]。native Collider のポインターを公開しない。
public readonly struct RaycastHit
{
    internal RaycastHit(GameObject gameObject, Vector3 point, Vector3 normal, float distance)
    { GameObject = gameObject; Point = point; Normal = normal; Distance = distance; }
    /// @brief 当たった Collider を持つ GameObject。
    public GameObject GameObject { get; }
    /// @brief 当たった点。ワールド座標 [m]。
    [ApiContract(Units = "m", Coordinate = "world")]
    public Vector3 Point { get; }
    /// @brief 当たった面の単位法線。ワールド座標。
    [ApiContract(Units = "unit_direction", Coordinate = "world")]
    public Vector3 Normal { get; }
    /// @brief 検索の原点から当たった点までの距離 [m]。
    [ApiContract(Units = "m", Coordinate = "not_applicable")]
    public float Distance { get; }
}

/// @note Play の同期 callback 専用。現在の物理 World の確定 Collider を検索し、Transform の描画補間は使わない。
public sealed class ScriptPhysics
{
    internal ScriptPhysics(ScriptBinding owner) { m_owner = owner; }
    readonly ScriptBinding m_owner;
    /// @brief ワールドの重力加速度 [m/s^2]。
    [ApiContract(Units = "m/s^2", Coordinate = "world")]
    public Vector3 WorldGravity
   { get { ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner); return scope.Bridge.ReadWorldGravity(scope); } }
    /// @brief 2 つのレイヤーが衝突する設定か。
    /// @param a レイヤー番号 (0 〜 31)。
    /// @param b レイヤー番号 (0 〜 31)。範囲外は ArgumentOutOfRangeException。
    /// @return 衝突するなら true。
    [ApiContract(Call = "read")]
    public bool LayersCollide(int a, int b)
    {
        if ((uint)a >= 32u || (uint)b >= 32u) throw new ArgumentOutOfRangeException(nameof(a));
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.LayersCollide(scope, a, b);
    }
    /// @note direction は自動正規化する。向きが零なら false。距離は有限かつ非負 [m]。
    [ApiContract(ParameterUnits = new[] { "origin=m", "direction=direction", "maxDistance=m" }, ParameterCoordinates = new[] { "origin=world", "direction=world" }, Call = "read")]
    public bool Raycast(Vector3 origin, Vector3 direction, float maxDistance, out RaycastHit hit)
    {
        ValidateCast(origin, direction, maxDistance);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.Raycast(scope, origin, direction, maxDistance, out hit);
    }
    /// @brief 条件付きでレイを飛ばし、最も近い当たりを返す。
    /// @param origin 原点。ワールド座標 [m]。
    /// @param direction 方向。自動で正規化される。零なら false。
    /// @param maxDistance 最大距離 [m]。有限かつ非負。
    /// @param options レイヤーマスクなどの絞り込み条件。
    /// @param hit 最も近い当たり。当たらなければ既定値。
    /// @return 当たれば true。
    [ApiContract(ParameterUnits = new[] { "origin=m", "direction=direction", "maxDistance=m" }, ParameterCoordinates = new[] { "origin=world", "direction=world" }, Call = "read")]
    public bool Raycast(Vector3 origin, Vector3 direction, float maxDistance, PhysicsQueryOptions options, out RaycastHit hit)
    {
        ValidateCast(origin, direction, maxDistance); ValidateOptions(options);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.RaycastFiltered(scope, origin, direction, maxDistance, options, out hit);
    }
    /// @note radius は有限かつ非負 [m]。球以外の形状は既存自作物理の膨張 AABB 等の近似を使う。
    /// @note Point は native と同じく接触時の掃引球の中心。direction が零なら false。
    [ApiContract(ParameterUnits = new[] { "center=m", "radius=m", "direction=direction", "maxDistance=m" }, ParameterCoordinates = new[] { "center=world", "direction=world" }, Call = "read")]
    public bool SphereCast(Vector3 center, float radius, Vector3 direction, float maxDistance, out RaycastHit hit)
    {
        ValidateCast(center, direction, maxDistance); ValidateRadius(radius);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.SphereCast(scope, center, radius, direction, maxDistance, out hit);
    }
    /// @brief 条件付きで球を掃引し、最も近い当たりを返す。
    /// @param center 球の中心。ワールド座標 [m]。
    /// @param radius 球の半径 [m]。有限かつ非負。
    /// @param direction 方向。自動で正規化される。零なら false。
    /// @param maxDistance 最大距離 [m]。有限かつ非負。
    /// @param options レイヤーマスクなどの絞り込み条件。
    /// @param hit 最も近い当たり (Point は接触時の球の中心)。当たらなければ既定値。
    /// @return 当たれば true。
    [ApiContract(ParameterUnits = new[] { "center=m", "radius=m", "direction=direction", "maxDistance=m" }, ParameterCoordinates = new[] { "center=world", "direction=world" }, Call = "read")]
    public bool SphereCast(Vector3 center, float radius, Vector3 direction, float maxDistance, PhysicsQueryOptions options, out RaycastHit hit)
    {
        ValidateCast(center, direction, maxDistance); ValidateRadius(radius); ValidateOptions(options);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.SphereCastFiltered(scope, center, radius, direction, maxDistance, options, out hit);
    }
    /// @note 距離昇順。複数 Collider を持つ GameObject のヒットは形状ごとに残す。
    [ApiContract(ParameterUnits = new[] { "origin=m", "direction=direction", "maxDistance=m" }, ParameterCoordinates = new[] { "origin=world", "direction=world" }, Call = "read")]
    public RaycastHit[] RaycastAll(Vector3 origin, Vector3 direction, float maxDistance)
    {
        ValidateCast(origin, direction, maxDistance);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.RaycastAll(scope, origin, direction, maxDistance);
    }
    /// @brief 条件付きでレイを飛ばし、当たったものを距離の昇順ですべて返す。
    /// @param origin 原点。ワールド座標 [m]。
    /// @param direction 方向。自動で正規化される。
    /// @param maxDistance 最大距離 [m]。有限かつ非負。
    /// @param options レイヤーマスクなどの絞り込み条件。
    /// @return 当たりの配列。
    [ApiContract(ParameterUnits = new[] { "origin=m", "direction=direction", "maxDistance=m" }, ParameterCoordinates = new[] { "origin=world", "direction=world" }, Call = "read")]
    public RaycastHit[] RaycastAll(Vector3 origin, Vector3 direction, float maxDistance, PhysicsQueryOptions options)
    {
        ValidateCast(origin, direction, maxDistance); ValidateOptions(options);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.RaycastAllFiltered(scope, origin, direction, maxDistance, options);
    }
    /// @return 件数不足は Required/Written=0、出力未変更。成功時も余りを保持し、snapshot は一回の query の結果。
    [ApiContract(ParameterUnits = new[] { "origin=m", "direction=direction", "maxDistance=m" }, ParameterCoordinates = new[] { "origin=world", "direction=world" }, Call = "read", Failure = "insufficient_capacity_required_written0_output_unchanged; malformed_snapshot_throws_output_unchanged", Summary = "Reads all ordered collider hits into caller-owned storage; short output is unchanged and excess capacity is retained. Native snapshot/candidate memory and GameObject wrappers remain proportional to the result.")]
    public CollectionReadResult RaycastAll(Vector3 origin, Vector3 direction, float maxDistance, Span<RaycastHit> buffer, PhysicsQueryOptions? options = null)
    {
        ValidateCast(origin, direction, maxDistance); if (options.HasValue) ValidateOptions(options.Value);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.ReadRaycastAll(scope, origin, direction, maxDistance, buffer, options);
    }
    /// @note GameObject の重複を除き、順序は保証しない。零半径も既存 native の点接触判定を使う。
    [ApiContract(ParameterUnits = new[] { "center=m", "radius=m" }, ParameterCoordinates = new[] { "center=world" }, Call = "read")]
    public GameObject[] OverlapSphere(Vector3 center, float radius)
    {
        if (!center.IsFinite) throw new ArgumentOutOfRangeException(nameof(center));
        ValidateRadius(radius);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.OverlapSphere(scope, center, radius);
    }
    /// @brief 条件付きで、球と重なる GameObject を集める。重複は除かれ、順序は保証されない。
    /// @param center 球の中心。ワールド座標 [m]。
    /// @param radius 球の半径 [m]。有限かつ非負。
    /// @param options レイヤーマスクなどの絞り込み条件。
    /// @return 重なった GameObject の配列。
    [ApiContract(ParameterUnits = new[] { "center=m", "radius=m" }, ParameterCoordinates = new[] { "center=world" }, Call = "read")]
    public GameObject[] OverlapSphere(Vector3 center, float radius, PhysicsQueryOptions options)
    {
        if (!center.IsFinite) throw new ArgumentOutOfRangeException(nameof(center));
        ValidateRadius(radius); ValidateOptions(options);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.OverlapSphereFiltered(scope, center, radius, options);
    }
    /// @return 件数不足は Required/Written=0、出力未変更。GameObject 重複は除去し、成功時も余りを保持する。
    [ApiContract(ParameterUnits = new[] { "center=m", "radius=m" }, ParameterCoordinates = new[] { "center=world" }, Call = "read", Failure = "insufficient_capacity_required_written0_output_unchanged; malformed_snapshot_throws_output_unchanged", Summary = "Reads every unique overlapping GameObject into caller-owned storage, preserving short buffers and unused tail. Native snapshots and managed identity wrappers require result-sized working memory.")]
    public CollectionReadResult OverlapSphere(Vector3 center, float radius, Span<GameObject> buffer, PhysicsQueryOptions? options = null)
    {
        if (!center.IsFinite) throw new ArgumentOutOfRangeException(nameof(center));
        ValidateRadius(radius); if (options.HasValue) ValidateOptions(options.Value);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.ReadOverlapSphere(scope, center, radius, buffer, options);
    }
    static void ValidateOptions(PhysicsQueryOptions options)
    {
        if ((uint)options.Triggers > 2) throw new ArgumentOutOfRangeException(nameof(options));
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (options.Ignore is not null && options.Ignore.SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The ignored object belongs to another scene.");
    }
    static void ValidateCast(Vector3 origin, Vector3 direction, float maxDistance)
    {
        if (!origin.IsFinite || !direction.IsFinite || !float.IsFinite(direction.LengthSquared)
            || !float.IsFinite(maxDistance) || maxDistance < 0f)
            throw new ArgumentOutOfRangeException(nameof(origin));
    }
    static void ValidateRadius(float radius)
    { if (!float.IsFinite(radius) || radius < 0f) throw new ArgumentOutOfRangeException(nameof(radius)); }
}
