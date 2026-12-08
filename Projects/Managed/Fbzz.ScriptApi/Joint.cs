/// @file    Joint.cs
/// @brief   FixedUpdate 操作と実 Joint row birth を持つ型付き SDK。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
namespace Fbzz;
/// @brief Joint の種類。FIXED は相対位置と回転を固定 (溶接)、DISTANCE は距離を保つ棒、ROPE は最大距離だけを拘束 (たるむ)、SPRING は剛性と減衰を持つバネ、HINGE は 1 軸で回る蝶番、SLIDER は 1 軸方向にだけ動く、CHAIN は複数の剛体を節間距離で数珠つなぎにする。
public enum JointType { FIXED = 0, DISTANCE = 1, ROPE = 2, SPRING = 3, HINGE = 4, SLIDER = 5, CHAIN = 6 }
/// @brief 同じ GameObject の RigidBody と相手の剛体を物理の拘束で結ぶ Joint の型付き facade。接続・変更は Play 中の FixedUpdate だけで行える。
/// @note 接続先は GameObject recipe。保持済み RigidBody facade の lifetime を自動で復活させない。
public sealed class Joint : NativeComponent
{
    internal Joint(GameObject owner, ulong token = 0) : base(owner, 34, token) { }
    /// @brief 契約 (ManagedServiceSelectors.inl) の selector を名前で呼ぶ。書き込みは FixedUpdate だけで受け付ける。
    NativeServiceResult Call(JointSelector selector, ReadOnlySpan<float> values = default, GameObject? target = null)
    {
        if (!ManagedServiceSelectors.IsRead(selector) && ScriptApiRuntime.RequireScope().Callback != ScriptCallback.FIXED_UPDATE)
            throw new InvalidOperationException("Joint mutations require FixedUpdate in Play.");
        return Invoke(selector, values: values, related: target);
    }
    /// @brief 実際に物理へ拘束が張られているか。相手が見つからない・剛体が無いときは false。
    [ApiContract(Read = "query", RunModes = new[] { "Play" })]
    public bool IsConnected => Call(JointSelector.IS_CONNECTED).Flag;
    /// @brief この拘束を物理の更新対象にするか。書き込みは FixedUpdate だけ。
    [ApiContract(Read = "query", Write = "fixed", RunModes = new[] { "Play" })]
    public bool Enabled { get => Call(JointSelector.GET_ENABLED).Flag; set => Call(JointSelector.SET_ENABLED, [value ? 1 : 0]); }
    /// @brief 現在の Joint の種類。
    [ApiContract(Read = "query", RunModes = new[] { "Play" })]
    public JointType Type => (JointType)Call(JointSelector.GET_TYPE).Int32;
    /// @brief 接続先のオブジェクト。接続していなければ null。
    [ApiContract(Read = "query", RunModes = new[] { "Play" })]
    public GameObject? ConnectedObject => Call(JointSelector.GET_CONNECTED_OBJECT).GameObject;
    /// @brief 設定された距離 [m]。DISTANCE は保つ距離、ROPE は最大距離、SPRING は自然長、CHAIN は節間距離。
    [ApiContract(Read = "query", Units = "m", RunModes = new[] { "Play" })]
    public float Distance => Call(JointSelector.GET_DISTANCE).Scalar;
    /// @brief 今の 2 つの剛体の間の距離 [m]。
    [ApiContract(Read = "query", Units = "m", RunModes = new[] { "Play" })]
    public float CurrentDistance => Call(JointSelector.GET_CURRENT_DISTANCE).Scalar;
    /// @brief 相手の剛体と相対位置・回転を固定して接続する。FixedUpdate だけで呼べる。
    /// @param target 接続先。現在のシーンの、剛体を持つオブジェクト。
    /// @return 接続できれば true。自分が削除予約中、または接続先が不正なときは何も変えずに false。
    [ApiContract(Call = "fixed", RunModes = new[] { "Play" }, Failure = "false_and_row_unchanged_for_missing_pending_self_or_invalid_target; invalid_scope_throws")]
    public bool TryConnectFixed(GameObject target)
    {
        ArgumentNullException.ThrowIfNull(target);
        return Call(JointSelector.CONNECT_FIXED, target: target).Flag;
    }
    /// @brief 相手の剛体との距離を保つ棒として接続する。FixedUpdate だけで呼べる。
    /// @param target 接続先。現在のシーンの、剛体を持つオブジェクト。
    /// @param distance 保つ距離 [m]。
    /// @return 接続できれば true。接続先が不正なときは何も変えずに false。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "distance=m" }, RunModes = new[] { "Play" })]
    public bool TryConnectDistance(GameObject target, float distance = 0)
    {
        ArgumentNullException.ThrowIfNull(target);
        return Call(JointSelector.CONNECT_DISTANCE, [distance], target).Flag;
    }
    /// @brief 相手の剛体との最大距離だけを拘束するロープとして接続する。FixedUpdate だけで呼べる。
    /// @param target 接続先。現在のシーンの、剛体を持つオブジェクト。
    /// @param maxLength 最大距離 [m]。
    /// @return 接続できれば true。接続先が不正なときは何も変えずに false。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "maxLength=m" }, RunModes = new[] { "Play" })]
    public bool TryConnectRope(GameObject target, float maxLength = 0)
    {
        ArgumentNullException.ThrowIfNull(target);
        return Call(JointSelector.CONNECT_ROPE, [maxLength], target).Flag;
    }
    /// @brief 相手の剛体とバネで接続する。FixedUpdate だけで呼べる。
    /// @param target 接続先。現在のシーンの、剛体を持つオブジェクト。
    /// @param restLength 自然長 [m]。
    /// @param stiffness 剛性 [N/m]。負値は例外になる。
    /// @param damping 減衰係数。負値は例外になる。
    /// @return 接続できれば true。接続先が不正なときは何も変えずに false。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "restLength=m", "stiffness=N/m", "damping=native_damping_coefficient" }, RunModes = new[] { "Play" })]
    public bool TryConnectSpring(GameObject target, float restLength, float stiffness, float damping) {
        ArgumentNullException.ThrowIfNull(target);
        if (stiffness < 0 || damping < 0) throw new ArgumentOutOfRangeException(nameof(stiffness));
        return Call(JointSelector.CONNECT_SPRING, [restLength, stiffness, damping], target).Flag;
    }
    /// @brief 相手の剛体と蝶番 (1 軸回転) で接続する。FixedUpdate だけで呼べる。
    /// @param target 接続先。現在のシーンの、剛体を持つオブジェクト。
    /// @param worldAxis 回転軸 (ワールド座標)。長さが 0 や非有限の値は例外になる。
    /// @param localAnchor 自分側のアンカー (自分のローカル座標) [m]。
    /// @param connectedLocalAnchor 相手側のアンカー (相手のローカル座標) [m]。2 つのアンカーが重なる。
    /// @return 接続できれば true。接続先が不正なときは何も変えずに false。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "worldAxis=direction", "localAnchor=m", "connectedLocalAnchor=m" }, ParameterCoordinates = new[] { "worldAxis=world", "localAnchor=owner_local", "connectedLocalAnchor=connected_local" }, RunModes = new[] { "Play" })]
    public bool TryConnectHinge(GameObject target, Vector3 worldAxis, Vector3 localAnchor = default, Vector3 connectedLocalAnchor = default) {
        ArgumentNullException.ThrowIfNull(target); Axis(worldAxis);
        return Call(JointSelector.CONNECT_HINGE, [worldAxis.X, worldAxis.Y, worldAxis.Z, localAnchor.X, localAnchor.Y, localAnchor.Z,
            connectedLocalAnchor.X, connectedLocalAnchor.Y, connectedLocalAnchor.Z], target).Flag;
    }
    /// @brief 相手の剛体と 1 軸方向にだけ動くスライダーで接続する。FixedUpdate だけで呼べる。
    /// @param target 接続先。現在のシーンの、剛体を持つオブジェクト。
    /// @param worldAxis 移動軸 (ワールド座標)。長さが 0 や非有限の値は例外になる。
    /// @return 接続できれば true。接続先が不正なときは何も変えずに false。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "worldAxis=direction" }, ParameterCoordinates = new[] { "worldAxis=world" }, RunModes = new[] { "Play" })]
    public bool TryConnectSlider(GameObject target, Vector3 worldAxis) {
        ArgumentNullException.ThrowIfNull(target);
        Axis(worldAxis);
        return Call(JointSelector.CONNECT_SLIDER, [worldAxis.X, worldAxis.Y, worldAxis.Z], target).Flag;
    }
    /// @brief 自分と複数の剛体を節間距離で数珠つなぎに接続する。すべての接続先を検証してから一度だけ変更する。FixedUpdate だけで呼べる。
    /// @param targets 自分の次から並べる接続先。重複や不正な要素があれば何も変えずに false。
    /// @param segmentLength 節間距離 [m]。非有限値は例外になる。
    /// @param iterations 拘束の反復回数。1 以上で、多いほど伸びにくく重くなる。
    /// @return 接続できれば true。
    /// @note 全 targets と候補 row を検証してから一度だけ変更する。内部 packet 境界は chain 上限ではない。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "segmentLength=m" }, RunModes = new[] { "Play" }, Failure = "false_and_row_unchanged_on_any_invalid_or_duplicate_target; whole_chain_preflight_before_publication; invalid_scope_throws")]
    public bool TryConnectChain(ReadOnlySpan<GameObject> targets, float segmentLength = 0, int iterations = 4) {
        ScriptExecutionScope scope = Scope();
        if (scope.Callback != ScriptCallback.FIXED_UPDATE) throw new InvalidOperationException("Joint mutations require FixedUpdate.");
        if (!float.IsFinite(segmentLength) || iterations < 1) throw new ArgumentOutOfRangeException(nameof(iterations));
        return scope.Bridge.ConnectJointChain(scope, GameObject.ObjectId, targets, segmentLength, iterations);
    }
    /// @brief Joint を即座に無効な状態にし、物理への登録を外す。row の後始末は遅延される。FixedUpdate だけで呼べる。
    [ApiContract(Call = "fixed", RunModes = new[] { "Play" }, Summary = "Marks the Joint absent immediately and disables physical registration before deferred row cleanup. An explicit later lookup obtains a new birth after re-addition.")]
    public void Break() => Call(JointSelector.BREAK);
    /// @brief 可動範囲を設定する。FixedUpdate だけで呼べる。
    /// @param lower 下限。HINGE は角度 [度]、SLIDER は軸方向の距離 [m]。
    /// @param upper 上限。単位は lower と同じ。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "lower=degree_for_hinge_m_for_slider", "upper=degree_for_hinge_m_for_slider" }, RunModes = new[] { "Play" })]
    public void SetLimits(float lower, float upper) => Call(JointSelector.SET_LIMITS, [lower, upper]);
    /// @brief 可動範囲の制限を解除する。FixedUpdate だけで呼べる。
    [ApiContract(Call = "fixed", RunModes = new[] { "Play" })]
    public void ClearLimits() => Call(JointSelector.CLEAR_LIMITS);
    /// @brief HINGE のモーターを設定する。FixedUpdate だけで呼べる。
    /// @param targetDegreesPerSecond 目標の角速度 [度/s]。
    /// @param maxTorque 軸へ掛けられるトルクの上限。負値は例外になる。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "targetDegreesPerSecond=degree/s", "maxTorque=native_motor_limit" }, RunModes = new[] { "Play" })]
    public void SetMotor(float targetDegreesPerSecond, float maxTorque) {
        if (maxTorque < 0) throw new ArgumentOutOfRangeException(nameof(maxTorque));
        Call(JointSelector.SET_MOTOR, [targetDegreesPerSecond, maxTorque]);
    }
    /// @brief HINGE のモーターを止める。FixedUpdate だけで呼べる。
    [ApiContract(Call = "fixed", RunModes = new[] { "Play" })]
    public void ClearMotor() => Call(JointSelector.CLEAR_MOTOR);
    /// @brief 距離を設定する。FixedUpdate だけで呼べる。
    /// @param value 距離 [m]。意味は Distance と同じ (種類によって保つ距離・最大距離・自然長・節間距離)。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "value=m" }, RunModes = new[] { "Play" })]
    public void SetDistance(float value) => Call(JointSelector.SET_DISTANCE, [value]);
    static void Axis(Vector3 value) {
        if (!value.IsFinite || !float.IsFinite(value.LengthSquared) || value.LengthSquared <= 0) throw new ArgumentOutOfRangeException(nameof(value));
    }
}
