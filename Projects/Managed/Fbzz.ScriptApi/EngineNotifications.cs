/// @file    EngineNotifications.cs
/// @brief   Animation・root motion・Sequence の同期通知用の所有値。
/// @author  Hasegawa Jin
/// @date    2026-10-06
namespace Fbzz;

/// @brief AnimationClip の Event Track を通過したときの合図。文字列と値は callback の後も保持できる。
/// @note native AnimationClip の Event Track を跨いだ合図。文字列と値は callback 後も保持できる。
public readonly struct AnimationEvent
{
    /// @brief AnimationEvent を作る。
    /// @param name イベント名。
    /// @param intParam 整数の引数。
    /// @param floatParam 浮動小数の引数。
    /// @param clipTime クリップ内の発火時刻 [s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public AnimationEvent(string name, int intParam, float floatParam, float clipTime)
    { Name = name; IntParam = intParam; FloatParam = floatParam; ClipTime = clipTime; }
    /// @brief イベント名。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public string Name { get; }
    /// @brief イベントに付いた整数の引数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int IntParam { get; }
    /// @brief イベントに付いた浮動小数の引数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public float FloatParam { get; }
    /// @brief クリップ内でイベントが置かれた時刻 [s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "s")]
    public float ClipTime { get; }
}

/// @brief Animator がクリップから取り出したルートモーションの 1 回分の差分。
/// @note Animator の抽出直後の差分。ExtractOnly の適用は作者が行い、物理変更は次の FixedUpdate に渡す。
public readonly struct RootMotionInfo
{
    /// @brief RootMotionInfo を作る。
    /// @param deltaPosition ローカル座標の移動量 [m]。
    /// @param deltaRotation ローカル座標の回転量。
    /// @param worldDeltaPosition ワールド座標の移動量 [m]。
    /// @param worldVelocity ワールド座標の速度 [m/s]。
    /// @param deltaSeconds この差分に対応する経過時間 [s]。
    /// @param appliedByEngine エンジンが既に Transform へ適用したなら true。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public RootMotionInfo(Vector3 deltaPosition, Quaternion deltaRotation, Vector3 worldDeltaPosition,
        Vector3 worldVelocity, float deltaSeconds, bool appliedByEngine)
    { DeltaPosition = deltaPosition; DeltaRotation = deltaRotation; WorldDeltaPosition = worldDeltaPosition;
        WorldVelocity = worldVelocity; DeltaSeconds = deltaSeconds; AppliedByEngine = appliedByEngine; }
    /// @brief ローカル座標のルートの移動量 [m]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m", Coordinate = "local")]
    public Vector3 DeltaPosition { get; }
    /// @brief ローカル座標のルートの回転量 (クォータニオン XYZW)。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Coordinate = "local", Units = "quaternion_xyzw")]
    public Quaternion DeltaRotation { get; }
    /// @brief ワールド座標のルートの移動量 [m]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m", Coordinate = "world")]
    public Vector3 WorldDeltaPosition { get; }
    /// @brief ワールド座標のルートの速度 [m/s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "m/s", Coordinate = "world")]
    public Vector3 WorldVelocity { get; }
    /// @brief この差分に対応する経過時間 [s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "s")]
    public float DeltaSeconds { get; }
    /// @brief エンジンが既にこの差分を適用したか。false なら適用は作者が行い、物理への変更は次の FixedUpdate に渡す。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public bool AppliedByEngine { get; }
}

/// @brief Sequence の Event Track が発火したときの合図。
/// @note binding 付き EventTrack は OnSequenceEvent、binding 無しは Events.Subscribe&lt;SequenceEvent&gt; へ同期配送する。
/// @note public field は通常の型付き Events の保存 codec と共有する所有値。書き換えても Engine の key は変わらない。
[System.Serializable]
public struct SequenceEvent
{
    /// @brief SequenceEvent を作る。
    /// @param name イベント名。
    /// @param intParam 整数の引数。
    /// @param floatParam 浮動小数の引数。
    /// @param sequenceTime Sequence 内の発火時刻 [s]。
    /// @param sequenceName 発火した Sequence の名前。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public SequenceEvent(string name, int intParam, float floatParam, float sequenceTime, string sequenceName)
    { Name = name; IntParam = intParam; FloatParam = floatParam; SequenceTime = sequenceTime; SequenceName = sequenceName; }
    /// @brief イベント名。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Write = "any")]
    public string Name;
    /// @brief イベントに付いた整数の引数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Write = "any")]
    public int IntParam;
    /// @brief イベントに付いた浮動小数の引数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Write = "any")]
    public float FloatParam;
    /// @brief Sequence 内でイベントが置かれた時刻 [s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Write = "any", Units = "s")]
    public float SequenceTime;
    /// @brief イベントを発火した Sequence の名前。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Write = "any")]
    public string SequenceName;
}
