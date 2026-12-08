/// @file    Transform.cs
/// @brief   Transform の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note 各操作で現在の callback と対象寿命を照合する。取得時の権限は保持しない。
public sealed class Transform : Component, IEquatable<Transform>
{
    internal Transform(GameObject owner) { m_owner = owner; }
    readonly GameObject m_owner;
    /// @brief 同じ GameObject の Transform か比較する。
    /// @param other 比較先。
    public bool Equals(Transform? other) => other is not null && m_owner.Equals(other.m_owner);
    /// @brief object との比較。Transform なら Equals(Transform) と同じ。
    /// @param other 比較先。
    public override bool Equals(object? other) => other is Transform transform && Equals(transform);
    /// @brief 所有する GameObject から求めるハッシュ値。
    public override int GetHashCode() => HashCode.Combine(m_owner, 0U);
    /// @brief この Transform を持つ GameObject。
    public override GameObject GameObject => m_owner;
    /// @brief 所有する GameObject がまだ生きているか。
    public override bool IsAlive => m_owner.IsAlive;
    /// @brief 親から見たローカル座標 [m]。ローカルが正本で、書き込みは親と子孫のワールド姿勢へ即時に反映される。非有限値の書き込みは ArgumentOutOfRangeException。
    [ApiContract(Units = "m", Coordinate = "local_parent_space", Failure = "invalid_scope_lifetime_or_nonfinite_write_throws; local_is_authoritative; write_synchronizes_parent_and_descendants")]
    public Vector3 LocalPosition
   {
        get { ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); return scope.Bridge.ReadPosition(scope, m_owner.ObjectId, false); }
        set { ValidateFinite(value); ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); scope.Bridge.WritePosition(scope, m_owner.ObjectId, value, false); }
    }
    /// @brief ワールド座標 [m]。書き込むとローカルの正本を求め直し、親子へ即時に反映される。非有限値の書き込みは ArgumentOutOfRangeException。
    [ApiContract(Units = "m", Coordinate = "world", Failure = "invalid_scope_lifetime_or_nonfinite_write_throws; local_is_authoritative; write_synchronizes_parent_and_descendants")]
    public Vector3 WorldPosition
   {
        get { ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); return scope.Bridge.ReadPosition(scope, m_owner.ObjectId, true); }
        set { ValidateFinite(value); ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); scope.Bridge.WritePosition(scope, m_owner.ObjectId, value, true); }
    }
    /// @note WorldPosition と同じワールド座標 [m]。書き込みは親子の即時同期を伴う。
    [ApiContract(Units = "m", Coordinate = "world", Failure = "invalid_scope_lifetime_or_nonfinite_write_throws; local_is_authoritative; write_synchronizes_parent_and_descendants")]
    public Vector3 Position
    {
        get => WorldPosition;
        set => WorldPosition = value;
    }
    /// @note ローカルの正本。有限で長さ EPSILON 以上の値だけを書き、入力の成分を保持する。子孫のワールド姿勢へ即時反映する。
    [ApiContract(Units = "unitless_quaternion_xyzw", Coordinate = "local", Failure = "nonfinite_or_length_below_EPSILON_write_throws; write_synchronizes_descendants")]
    public Quaternion LocalRotation
   {
        get { ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); return scope.Bridge.ReadRotation(scope, m_owner.ObjectId, false); }
        set => WriteRotation(value, world: false);
    }
    /// @note 読み取りは同期済みのワールド回転。書き込みは親の回転からローカルの正本を求め、子孫へ即時反映する。
    [ApiContract(Units = "unitless_quaternion_xyzw", Coordinate = "world", Failure = "invalid_scope_lifetime_or_invalid_pose_throws; nonfinite_or_length_below_EPSILON_write_throws; local_is_authoritative; write_synchronizes_parent_and_descendants")]
    public Quaternion WorldRotation
   {
        get { ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); return scope.Bridge.ReadRotation(scope, m_owner.ObjectId, true); }
        set => WriteRotation(value, world: true);
    }
    /// @note WorldRotation と同じワールド回転。親に対する回転は LocalRotation を使う。
    [ApiContract(Units = "unitless_quaternion_xyzw", Coordinate = "world", Failure = "invalid_scope_lifetime_or_invalid_pose_throws; nonfinite_or_length_below_EPSILON_write_throws; local_is_authoritative; write_synchronizes_parent_and_descendants")]
    public Quaternion Rotation
    {
        get => WorldRotation;
        set => WorldRotation = value;
    }
    void WriteRotation(Quaternion value, bool world)
    {
        float length = value.Length;
        if (!value.IsFinite || !float.IsFinite(length) || length < Mathf.EPSILON)
            throw new ArgumentOutOfRangeException(nameof(value), "Rotation must be finite and nondegenerate.");
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (world) scope.Bridge.WriteWorldRotation(scope, m_owner.ObjectId, value);
        else scope.Bridge.WriteLocalRotation(scope, m_owner.ObjectId, value);
    }
    /// @note 零・負の成分も許可するローカル拡縮。親と子孫のワールド姿勢へ即時反映する。
    [ApiContract(Units = "ratio", Coordinate = "local", Failure = "invalid_scope_lifetime_or_nonfinite_write_throws; zero_and_negative_components_allowed")]
    public Vector3 LocalScale
   {
        get { ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); return scope.Bridge.ReadLocalScale(scope, m_owner.ObjectId); }
        set { ValidateFinite(value); ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); scope.Bridge.WriteLocalScale(scope, m_owner.ObjectId, value); }
    }
    /// @brief ワールド空間での前方向 (+Z) の単位ベクトル。
    [ApiContract(Units = "unit_direction", Coordinate = "world")]
    public Vector3 Forward => ReadDirection(0);
    /// @brief ワールド空間での右方向 (+X) の単位ベクトル。
    [ApiContract(Units = "unit_direction", Coordinate = "world")]
    public Vector3 Right => ReadDirection(1);
    /// @brief ワールド空間での上方向 (+Y) の単位ベクトル。
    [ApiContract(Units = "unit_direction", Coordinate = "world")]
    public Vector3 Up => ReadDirection(2);
    Vector3 ReadDirection(uint direction)
    { ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(); return scope.Bridge.ReadDirection(scope, m_owner.ObjectId, direction); }

    /// @note degrees は [deg]。C++ proxy と同じ delta * LocalRotation の順で回す。長さ EPSILON 未満の軸は native の no-op。
    [ApiContract(ParameterUnits = new[] { "axis=unit_direction", "degrees=deg" }, ParameterCoordinates = new[] { "axis=local_axes" })]
    public void Rotate(Vector3 axis, float degrees)
    {
        ValidateFinite(axis);
        if (!float.IsFinite(degrees)) throw new ArgumentOutOfRangeException(nameof(degrees), "Angle must be finite.");
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        scope.Bridge.Rotate(scope, m_owner.ObjectId, axis, degrees);
    }
    /// @note worldTarget はワールド位置 [m]。重なる対象は native の退化閾値で回転を維持する。
    [ApiContract(ParameterUnits = new[] { "worldTarget=m" }, ParameterCoordinates = new[] { "worldTarget=world" })]
    public void LookAt(Vector3 worldTarget)
    {
        ValidateFinite(worldTarget);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        scope.Bridge.LookAt(scope, m_owner.ObjectId, worldTarget);
    }
    /// @note delta はローカル軸に沿ったメートル単位の変位。
    [ApiContract(ParameterUnits = new[] { "delta=m" }, ParameterCoordinates = new[] { "delta=local_axes" })]
    public void TranslateLocal(Vector3 delta)
    {
        ValidateFinite(delta);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        scope.Bridge.TranslateLocal(scope, m_owner.ObjectId, delta);
    }
    /// @note delta はワールド軸のメートル単位。既存 world setter で親子を即時同期する。
    [ApiContract(ParameterUnits = new[] { "delta=m" }, ParameterCoordinates = new[] { "delta=world_axes" })]
    public void TranslateWorld(Vector3 delta) { ValidateFinite(delta); WorldPosition += delta; }
    /// @note destination はワールド位置、距離は非負のメートル。時間は内部で掛けない。
    [ApiContract(ParameterUnits = new[] { "destination=m", "maxDistance=m", "stopDistance=m" }, ParameterCoordinates = new[] { "destination=world" })]
    public void MoveTowardsWorld(Vector3 destination, float maxDistance, float stopDistance = 0f)
    {
        ValidateFinite(destination);
        if (!float.IsFinite(maxDistance) || maxDistance < 0f || !float.IsFinite(stopDistance) || stopDistance < 0f)
            throw new ArgumentOutOfRangeException(nameof(maxDistance), "Distances must be finite and nonnegative.");
        Vector3 current = WorldPosition;
        double x = (double)destination.X - current.X;
        double y = (double)destination.Y - current.Y;
        double z = (double)destination.Z - current.Z;
        double distance = Math.Sqrt(x * x + y * y + z * z);
        if (distance <= stopDistance || maxDistance == 0f) return;
        double scale = Math.Min(maxDistance, distance - stopDistance) / distance;
        WorldPosition = new Vector3((float)(current.X + x * scale), (float)(current.Y + y * scale), (float)(current.Z + z * scale));
    }
    static void ValidateFinite(Vector3 value)
    {
        if (!value.IsFinite) throw new ArgumentOutOfRangeException(nameof(value), "Transform values must be finite.");
    }
}
