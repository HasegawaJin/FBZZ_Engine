/// @file    Ragdoll.cs
/// @brief   Ragdoll の型付き Component facade と、プロファイル・駆動空間・駆動設定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Globalization;
using System.Text;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;

namespace Fbzz;

/// @brief ラグドールの関節・筋力の既定プロファイル。MECH は機械向け、HUMANOID は人型向け。SetProfile で選ぶ。
public enum RagdollProfile { MECH = 0, HUMANOID = 1 }

/// @brief 骨の駆動の目標を解釈する空間。Parent は親の骨から見た相対、World はワールド。
public enum RagdollDriveSpace { Parent = 0, World = 1 }

/// @brief Hz・減衰比・N・N·m。周波数または出力0は該当する駆動を停止する。
public struct RagdollDriveSettings
{
    /// @brief この骨の駆動を有効にするか。
    public bool Enabled;
    /// @brief 目標を解釈する空間。既定は Parent。
    public RagdollDriveSpace Space;
    /// @brief 位置を目標へ引き戻すばねの周波数 [Hz]。0 で位置の駆動は止まる。既定は 0。
    public float LinearFrequency;
    /// @brief 回転を目標へ引き戻すばねの周波数 [Hz]。0 で回転の駆動は止まる。既定は 4。
    public float AngularFrequency;
    /// @brief 位置の駆動の減衰比 (無次元)。1 で臨界減衰。既定は 1。
    public float LinearDampingRatio;
    /// @brief 回転の駆動の減衰比 (無次元)。1 で臨界減衰。既定は 1。
    public float AngularDampingRatio;
    /// @brief 位置の駆動が出せる力の上限 [N]。0 で位置の駆動は止まる。既定は 0。
    public float MaxForce;
    /// @brief 回転の駆動が出せるトルクの上限 [N·m]。0 で回転の駆動は止まる。既定は 100。
    public float MaxTorque;
    /// @brief アニメーションの目標速度に掛ける倍率 (無次元)。既定は 1。
    public float TargetVelocityMultiplier;
    /// @brief 既定値 (Parent 空間、角周波数 4 Hz、減衰比 1、最大トルク 100 N·m、位置の駆動なし) で作る。
    public RagdollDriveSettings()
    {
        Enabled = true; Space = RagdollDriveSpace.Parent;
        LinearFrequency = 0; AngularFrequency = 4;
        LinearDampingRatio = 1; AngularDampingRatio = 1;
        MaxForce = 0; MaxTorque = 100; TargetVelocityMultiplier = 1;
    }
}

/// @brief 骨格を物理で動かす Ragdoll Component の型付き facade。書き込み系は Play 中だけ許可される。
public sealed partial class Ragdoll : NativeComponent
{
    internal Ragdoll(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.RAGDOLL, lifetimeToken) { }
    /// @brief Ragdoll の処理を進めるか。書き込みは Play 中のみ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "fixed", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(RagdollSelector.GET_ENABLED).Flag; set => Invoke(RagdollSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 物理が効いている最中か (Begin / BeginActive の後で End 前)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsActive => Invoke(RagdollSelector.GET_IS_ACTIVE).Flag;
    /// @brief 筋力で立った姿勢を支えている最中か。押されて崩れた瞬間に false になる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsStanding => Invoke(RagdollSelector.GET_IS_STANDING).Flag;
    /// @brief 物理の適用率。0 で完全にアニメーション、1 で完全に物理。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "0_to_1")]
    public float Weight => Invoke(RagdollSelector.GET_WEIGHT).Scalar;
    /// @brief アニメーション姿勢から最も離れた骨の距離 [m]。物理がどれだけ効いているかの目安。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float Deviation => Invoke(RagdollSelector.GET_DEVIATION).Scalar;
    /// @brief 直近の更新で何をしたかを表す短い名前 ("Running" や、動かない理由の "NoAnimator"・"NoSkinnedMesh"・"NoBones" など)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string Status => Invoke(RagdollSelector.GET_STATUS).String;
    /// @brief 組み上がった剛体の数。0 なら根の骨が見つかっていない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int ParticleCount => Invoke(RagdollSelector.GET_PARTICLE_COUNT).Int32;
    /// @brief サーボのトルク上限に張り付いている関節の数。0 でなければどこかが力負けしている。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int SaturatedJointCount => Invoke(RagdollSelector.GET_SATURATED_JOINT_COUNT).Int32;
    /// @brief 可動域の限界に食い込んでいる関節の数。0 でなければ、アニメーションが可動域の外まで曲げている。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int LimitedJointCount => Invoke(RagdollSelector.GET_LIMITED_JOINT_COUNT).Int32;
    /// @brief このフレームで解いた接触の数。落下しているのに 0 なら、床の Collider が無い可能性がある。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int ContactCount => Invoke(RagdollSelector.GET_CONTACT_COUNT).Int32;
    /// @brief プロファイルのどの規則にも当たらなかった骨の数。0 でなければ、その骨は可動域や太さが代替値のままになる。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int UnmatchedBoneCount => Invoke(RagdollSelector.GET_UNMATCHED_BONE_COUNT).Int32;
    /// @brief 物理にする部分木の根の数。0 なら骨格の根から (全身)。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int RootCount => Invoke(RagdollSelector.GET_ROOT_COUNT).Int32;
    /// @brief 現在の姿勢を捕獲して脱力し、崩れ始める。Play の FixedUpdate 内のみ。Ragdoll が無ければ追加される。
    /// @param holdSeconds 0 より大きければ、その秒数の後に自動でアニメーションへ戻り始める。0 なら End を呼ぶまで続く。
    /// @param maxWeight 保持中の物理の適用率 (0 〜 1)。1 で完全に物理、小さくすると再生中のクリップの上に押された分だけ乗る。
    /// @param gravityScale この起動での重力の倍率 (無次元)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "holdSeconds=s", "maxWeight=0_to_1", "gravityScale=dimensionless" }, Summary = "Captures the current pose and starts passive ragdoll; zero hold continues until End.")]
    public void Begin(float holdSeconds = 0, float maxWeight = 1, float gravityScale = 1) => Invoke(RagdollSelector.BEGIN, values: [holdSeconds, maxWeight, gravityScale]);
    /// @brief 立ったまま物理を効かせ始める (アクティブラグドール)。各関節が毎フレームのアニメーション姿勢へ引き戻すので、押されない間は絵がクリップのままになる。Play の FixedUpdate 内のみ。
    /// @param holdSeconds 0 より大きければ、その秒数の後に自動でアニメーションへ戻り始める。0 なら End を呼ぶか支え切れず崩れるまで続く。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "holdSeconds=s" })]
    public void BeginActive(float holdSeconds = 0) => Invoke(RagdollSelector.BEGIN_ACTIVE, values: [holdSeconds]);
    /// @brief 物理を終え、ブレンドアウト時間をかけてアニメーションへ戻る。Play の FixedUpdate 内のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed")]
    public void End() => Invoke(RagdollSelector.END);
    /// @brief すべての剛体へ一律に速度を足す。倒れる向きはここで決まる。Play の FixedUpdate 内のみ。
    /// @param velocity 足す速度。ワールド座標 [m/s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "velocity=m/s" }, ParameterCoordinates = new[] { "velocity=world" })]
    public void Push(Vector3 velocity) => Invoke(RagdollSelector.PUSH, values: [velocity.X, velocity.Y, velocity.Z]);
    /// @brief origin から radius の内側の剛体へ、距離で減衰させた速度を足す。Play の FixedUpdate 内のみ。
    /// @param origin 中心。ワールド座標 [m]。
    /// @param velocity 中心での速度。ワールド座標 [m/s]。
    /// @param radius 影響半径 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "origin=m", "velocity=m/s", "radius=m" }, ParameterCoordinates = new[] { "origin=world", "velocity=world" })]
    public void PushAt(Vector3 origin, Vector3 velocity, float radius) => Invoke(RagdollSelector.PUSH_AT, values: [origin.X, origin.Y, origin.Z, velocity.X, velocity.Y, velocity.Z, radius]);
    /// @brief 物理にする部分木の根を 1 本だけ選ぶ。Play の FixedUpdate 内のみ。
    /// @param rootBoneName 根にする骨の名前。空文字なら骨格の根。
    /// @param maxDepth 根から何段まで剛体にするか。0 なら葉まで。負値は拒否される。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Selects a single root and nonnegative maximum depth; an empty name selects the skeleton root.")]
    public void SetRoot(string rootBoneName, int maxDepth = 0) => Invoke(RagdollSelector.SET_ROOT, maxDepth, text: [rootBoneName]);
    /// @brief 物理にする部分木の根をまとめて差し替える。つながっていない骨を並べてよい。Play の FixedUpdate 内のみ。
    /// @param rootBoneNames 根にする骨の名前。空なら骨格の根に戻る。全名を検証してから 1 回で反映する。
    /// @param maxDepth 各根から何段まで剛体にするか。0 なら葉まで。負値は拒否される。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Validates and stages every root, then replaces the recipe once. Empty input restores the skeleton root; transfer packets do not limit total roots or name length.", Failure = "invalid_names_depth_or_transfer_failure_preserves_previous_recipe")]
    public void SetRoots(ReadOnlySpan<string> rootBoneNames, int maxDepth = 0) => WriteNames(rootBoneNames, maxDepth, false);
    /// @brief すべての剛体へ角速度を加算する。並進速度は変えない。Play の FixedUpdate 内のみ。
    /// @param angularVelocity 加える角速度。ワールド座標 [rad/s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "angularVelocity=rad/s" }, ParameterCoordinates = new[] { "angularVelocity=world" })]
    public void PushAngular(Vector3 angularVelocity) => Invoke(RagdollSelector.PUSH_ANGULAR, values: [angularVelocity.X, angularVelocity.Y, angularVelocity.Z]);
    /// @brief origin から radius の内側の剛体へ、距離で減衰させた角速度を加算する。Play の FixedUpdate 内のみ。
    /// @param origin 中心。ワールド座標 [m]。
    /// @param angularVelocity 中心での角速度。ワールド座標 [rad/s]。
    /// @param radius 影響半径 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "origin=m", "angularVelocity=rad/s", "radius=m" }, ParameterCoordinates = new[] { "origin=world", "angularVelocity=world" })]
    public void PushAngularAt(Vector3 origin, Vector3 angularVelocity, float radius) => Invoke(RagdollSelector.PUSH_ANGULAR_AT, values: [origin.X, origin.Y, origin.Z, angularVelocity.X, angularVelocity.Y, angularVelocity.Z, radius]);
    /// @brief ラグドールに掛かる重力加速度を設定する。Play の FixedUpdate 内のみ。
    /// @param gravity 重力加速度 [m/s^2]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "gravity=m/s^2" })]
    public void SetGravity(float gravity) => Invoke(RagdollSelector.SET_GRAVITY, values: [gravity]);
    /// @brief アニメーションと物理の切り替えにかける時間を設定する。Play の FixedUpdate 内のみ。
    /// @param blendIn 物理へ入る時間 [s]。
    /// @param blendOut アニメーションへ戻る時間 [s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "blendIn=s", "blendOut=s" })]
    public void SetBlend(float blendIn, float blendOut) => Invoke(RagdollSelector.SET_BLEND, values: [blendIn, blendOut]);
    /// @brief サーボの効き方を設定する。いずれもプロファイルが与える値への倍率で、1 が既定。Play の FixedUpdate 内のみ。
    /// @param stiffness トルク上限と剛性に掛かる倍率。下げるほど早く力負けする。
    /// @param falloff 根から 1 関節下がるごとに掛かる倍率 (0 〜 1 に丸められる)。下げるほど末端が流れる。
    /// @param damping サーボの減衰に掛かる倍率。下げるほど押された後に揺れ戻る。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Sets native profile-relative drive and damping multipliers; falloff clamps to zero-to-one.")]
    public void SetMuscle(float stiffness, float falloff, float damping) => Invoke(RagdollSelector.SET_MUSCLE, values: [stiffness, falloff, damping]);
    /// @brief 押された瞬間の力み具合を設定する。Play の FixedUpdate 内のみ。
    /// @param impactSlack 衝撃で抜けるサーボ出力の割合 (0 〜 1)。0 で押されても硬い。
    /// @param recoverySeconds 抜けた力みが戻るまでの時間 [s]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "impactSlack=0_to_1", "recoverySeconds=s" })]
    public void SetRecovery(float impactSlack, float recoverySeconds) => Invoke(RagdollSelector.SET_RECOVERY, values: [impactSlack, recoverySeconds]);
    /// @brief 姿勢差がこの距離を超えたら脱力へ移る距離を設定する。0 は自動脱力だけを無効にする。Play の FixedUpdate 内のみ。
    /// @param distance 距離 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "distance=m" })]
    public void SetCollapse(float distance) => Invoke(RagdollSelector.SET_COLLAPSE, values: [distance]);
    /// @brief 根の位置と骨長を保ったまま、目標からの変位と回転を制限する。他の設定は変えない。Play の FixedUpdate 内のみ。
    /// @param enabled 制限を有効にするか。
    /// @param maxDistance 目標からの変位の上限 [m]。
    /// @param maxDegrees 目標からの回転の上限 [deg]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "maxDistance=m", "maxDegrees=degree" })]
    public void SetStandingGuard(bool enabled, float maxDistance, float maxDegrees) => Invoke(RagdollSelector.SET_STANDING_GUARD, enabled ? 1 : 0, [maxDistance, maxDegrees]);
    /// @brief 関節・筋力の既定プロファイルを選ぶ。Play の FixedUpdate 内のみ。
    /// @param profile 使うプロファイル。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed")]
    public void SetProfile(RagdollProfile profile) => Invoke(RagdollSelector.SET_PROFILE, RuntimeComponentValue.EnumValue(profile));
    /// @brief 物理から除外する骨の枝をまとめて差し替える。全名を検証してから 1 回で反映する。Play の FixedUpdate 内のみ。
    /// @param rootBoneNames 除外する枝の根の骨名。空なら除外を解除する。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Atomically replaces excluded bone branches after staging all valid names; empty input clears the exclusions.", Failure = "invalid_names_or_transfer_failure_preserves_previous_recipe")]
    public void SetExcludedBranches(ReadOnlySpan<string> rootBoneNames) => WriteNames(rootBoneNames, 0, true);
    /// @brief 根を支える設定。Play の FixedUpdate 内のみ。
    /// @param scale 自重に対する支持の倍率 (無次元)。
    /// @param sag たわみ [m]。
    /// @param tiltDegrees 傾き [deg]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "scale=dimensionless", "sag=m", "tiltDegrees=degree" })]
    public void SetRootAnchor(float scale, float sag, float tiltDegrees) => Invoke(RagdollSelector.SET_ROOT_ANCHOR, values: [scale, sag, tiltDegrees]);
    /// @brief どの相手と接触を解くかを設定する。Play の FixedUpdate 内のみ。
    /// @param world 静的なワールドの Collider と接触するか。
    /// @param dynamic 動的な剛体と接触するか。
    /// @param self ラグドール自身の剛体同士で接触するか。
    /// @param whileActive アクティブラグドール中も接触を解くか。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed")]
    public void SetContacts(bool world, bool dynamic, bool self, bool whileActive) => Invoke(RagdollSelector.SET_CONTACTS, (world ? 1 : 0) | (dynamic ? 2 : 0) | (self ? 4 : 0) | (whileActive ? 8 : 0));
    /// @brief 床の代わりになる水平面の有効・無効を設定する。Play の FixedUpdate 内のみ。
    /// @param enabled 水平面を使うか。
    /// @param offset 水平面の高さの補正 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "offset=m" })]
    public void SetGroundPlane(bool enabled, float offset = 0) => Invoke(RagdollSelector.SET_GROUND_PLANE, enabled ? 1 : 0, [offset]);
    /// @brief 使う物理アセットを GUID または .ragdoll のパスで選ぶ。空文字ならプリセットに戻る。再読み込みに失敗したときは直前の有効な定義を保つ。Play の FixedUpdate 内のみ。
    /// @param reference アセットの参照。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Selects a GUID or .ragdoll asset; empty restores the preset. Invalid reloads retain the previous valid definition.")]
    public void SetPhysicsAsset(string reference) => Invoke(RagdollSelector.SET_PHYSICS_ASSET, text: [reference]);
    /// @brief 作成済みの剛体 1 つについて、アニメーションへの駆動を上書きする。周波数・力・トルクが 0 の軸は止まる。Play の FixedUpdate 内のみ。
    /// @param bone 対象の骨名。
    /// @param settings 駆動の設定。
    /// @return 対象の剛体が無ければ false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Overrides a built body's animation drive. Frequencies are Hz, force N, torque N*m; zero disables that axis.", Failure = "missing_body_returns_false_and_preserves_settings")]
    public bool SetBodyDrive(string bone, RagdollDriveSettings settings) => Invoke(RagdollSelector.SET_BODY_DRIVE,
        (settings.Enabled ? 1 : 0) | (RuntimeComponentValue.EnumValue(settings.Space) << 1),
        [settings.LinearFrequency, settings.AngularFrequency, settings.LinearDampingRatio,
         settings.AngularDampingRatio, settings.MaxForce, settings.MaxTorque, settings.TargetVelocityMultiplier], [bone]).Flag;
    /// @brief 駆動の上書きを解き、選択中のプロファイル (無ければ定義上) の駆動へ戻す。Play の FixedUpdate 内のみ。
    /// @param bone 対象の骨名。
    /// @return 対象の剛体が無ければ false。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Restores the selected profile drive or the authored drive if no profile is selected; returns false if the body is unavailable.")]
    public bool ClearBodyDrive(string bone) => Invoke(RagdollSelector.CLEAR_BODY_DRIVE, text: [bone]).Flag;
    /// @brief 剛体の表面の摩擦と反発を設定する。Play の FixedUpdate 内のみ。
    /// @param staticFriction 静止摩擦係数 (無次元)。
    /// @param dynamicFriction 動摩擦係数 (無次元)。
    /// @param restitution 反発係数 (0 〜 1)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "staticFriction=dimensionless", "dynamicFriction=dimensionless", "restitution=0_to_1" })]
    public void SetSurface(float staticFriction, float dynamicFriction, float restitution = 0) => Invoke(RagdollSelector.SET_SURFACE, values: [staticFriction, dynamicFriction, restitution]);
    void WriteNames(ReadOnlySpan<string> names, int depth, bool exclusions)
    {
        if (depth < 0) throw new ArgumentOutOfRangeException(nameof(depth));
        UTF8Encoding utf8 = new(false, true);
        foreach (string name in names) {
            ArgumentException.ThrowIfNullOrEmpty(name);
            if (name.IndexOf('\0') >= 0) throw new ArgumentException("Bone names cannot contain NUL.", nameof(names));
            utf8.GetByteCount(name);
        }
        ScriptExecutionScope scope = Scope();
        long token = InvokeInScope(scope, RagdollSelector.BEGIN_ROOT_TRANSFER, depth, [exclusions ? 1 : 0], [names.Length.ToString(CultureInfo.InvariantCulture)]).Integer;
        bool committed = false;
        try {
            for (int index = 0; index < names.Length; index++) {
                string name = names[index]; int start = 0; long offset = 0;
                while (start < name.Length) {
                    int length = Math.Min(8192, name.Length - start);
                    if (start + length < name.Length && char.IsHighSurrogate(name[start + length - 1])) length--;
                    string chunk = name.Substring(start, length); bool last = start + length == name.Length;
                    InvokeInScope(scope, RagdollSelector.APPEND_ROOT_NAME_CHUNK, token, [last ? 1 : 0],
                        [index.ToString(CultureInfo.InvariantCulture), offset.ToString(CultureInfo.InvariantCulture), chunk]);
                    offset += utf8.GetByteCount(chunk); start += length;
                }
            }
            InvokeInScope(scope, RagdollSelector.COMMIT_ROOT_TRANSFER, token, [], []); committed = true;
        } finally {
            if (!committed) {
                try { InvokeInScope(scope, RagdollSelector.ABORT_ROOT_TRANSFER, token, [], []); }
                catch (InvalidOperationException) { }
            }
        }
    }
}
