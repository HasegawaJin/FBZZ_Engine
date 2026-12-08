/// @file    ScriptScene.cs
/// @brief   自分と同じ Scene を検索する Script 用サービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Diagnostics.CodeAnalysis;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note 自分と同じ Scene を検索する。現在の callback とサービス所有者の寿命を照合する。
public sealed partial class ScriptScene
{
    internal ScriptScene(ScriptBinding owner) { m_owner = owner; }
    readonly ScriptBinding m_owner;
    /// @return 有効な一致が一個なら true。零個は false / null、複数一致は診断付きの拒否。
    [ApiContract(Failure = "false_and_null_when_missing; ambiguous_match_or_invalid_name_scope_throws", Call = "read")]
    public bool TryFind(string name, [NotNullWhen(true)] out GameObject? result, bool includeInactive = false)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        result = scope.Bridge.FindByName(scope, name, includeInactive);
        return result is not null;
    }

    /// @return 容量不足なら null。作成は Play の同期 callback だけ許可する。
    [ApiContract(Failure = "null_for_capacity_or_missing_prefab; invalid_arguments_or_scope_throws; constructor_has_no_live_scope; lifecycle_runs_from_ScriptSystem")]
    public GameObject? Create(string name = "GameObject")
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.CreateObject(scope, name, Vector3.ZERO, Quaternion.IDENTITY, false);
    }

    /// @brief 位置と向きを指定して空の GameObject を作る。Play の同期 callback 内のみ。
    /// @param name 名前。空文字や null は例外。
    /// @param position ワールド座標 [m]。有限であること。
    /// @param rotation ワールドの向き。有限かつ非退化であること。
    /// @return 作成した GameObject。容量不足なら null。
    [ApiContract(ParameterUnits = new[] { "position=m" }, ParameterCoordinates = new[] { "position=world" }, Failure = "null_for_capacity_or_missing_prefab; invalid_arguments_or_scope_throws; constructor_has_no_live_scope; lifecycle_runs_from_ScriptSystem")]
    public GameObject? Create(string name, Vector3 position, Quaternion rotation)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        if (!position.IsFinite || !rotation.IsFinite || !float.IsFinite(rotation.Length) || rotation.Length < Mathf.EPSILON)
            throw new ArgumentOutOfRangeException(nameof(position));
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.CreateObject(scope, name, position, rotation, true);
    }

    /// @note prefab は guid: 参照またはプロジェクト相対の .prefab path。single-root の既存 Prefab 復元を使う。
    /// @return アセット不在・容量不足なら null。Awake / Start は既存 ScriptSystem が駆動する。
    [ApiContract(Failure = "null_for_capacity_or_missing_prefab; invalid_arguments_or_scope_throws; constructor_has_no_live_scope; lifecycle_runs_from_ScriptSystem")]
    public GameObject? Instantiate(string prefab)
    {
        ArgumentException.ThrowIfNullOrEmpty(prefab);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.InstantiateObject(scope, prefab, Vector3.ZERO, Quaternion.IDENTITY, false);
    }

    /// @note position はワールド [m]。rotation は有限の非退化値を正規化して使用する。
    [ApiContract(ParameterUnits = new[] { "position=m" }, ParameterCoordinates = new[] { "position=world" }, Failure = "null_for_capacity_or_missing_prefab; invalid_arguments_or_scope_throws; constructor_has_no_live_scope; lifecycle_runs_from_ScriptSystem")]
    public GameObject? Instantiate(string prefab, Vector3 position, Quaternion rotation)
    {
        ArgumentException.ThrowIfNullOrEmpty(prefab);
        if (!position.IsFinite || !rotation.IsFinite || !float.IsFinite(rotation.Length) || rotation.Length < Mathf.EPSILON)
            throw new ArgumentOutOfRangeException(nameof(position));
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.InstantiateObject(scope, prefab, position, rotation, true);
    }

    /// @brief Prefab を、anchor のワールド姿勢で 1 つ生成する。Play 中のみ。
    /// @param prefab Prefab の参照 (guid: または .prefab のパス)。
    /// @param anchor 基準にする GameObject。
    /// @return 生成した GameObject。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "anchor_exact_current_scene_entity; spawned_object_has_independent_lifetime", Summary = "Captures a live anchor's world pose within this synchronous callback and instantiates a prefab at the captured pose. Subsequent anchor motion does not affect the new object.", Failure = "missing_prefab_or_capacity_returns_null; expired_foreign_scene_anchor_or_scope_throws_before_creation")]
    public GameObject? InstantiateAt(string prefab, GameObject anchor) => InstantiateAt(prefab, anchor, Vector3.ZERO, Quaternion.IDENTITY);
    /// @brief Prefab を、anchor の姿勢にローカルのずれを足して生成する。Play 中のみ。
    /// @param prefab Prefab の参照 (guid: または .prefab のパス)。
    /// @param anchor 基準にする GameObject。
    /// @param localOffset anchor のローカル軸でのずれ [m]。ワールドスケールの符号を含む。
    /// @return 生成した GameObject。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "localOffset=m" }, ParameterCoordinates = new[] { "localOffset=anchor_local_axes_with_signed_world_scale" }, Failure = "missing_prefab_or_capacity_returns_null; invalid_offset_expired_foreign_scene_anchor_or_scope_throws_before_creation")]
    public GameObject? InstantiateAt(string prefab, GameObject anchor, Vector3 localOffset)
        => InstantiateAt(prefab, anchor, localOffset, Quaternion.IDENTITY);
    /// @note World pose reads finish before the existing Prefab creation boundary suspends managed Engine access.
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "localOffset=m", "rotationOffset=unit_quaternion_xyzw" }, ParameterCoordinates = new[] { "localOffset=anchor_local_axes_with_signed_world_scale", "rotationOffset=anchor_local_rotation" }, Summary = "Captures the pose within the synchronous callback using existing reads; position includes signed ancestor scale, and rotation is anchorWorldRotation * rotationOffset. No live-follow relationship is added.", Failure = "missing_prefab_or_capacity_returns_null; nonfinite_or_nonunit_offset_expired_foreign_scene_anchor_or_scope_throws_before_creation")]
    public GameObject? InstantiateAt(string prefab, GameObject anchor, Vector3 localOffset, Quaternion rotationOffset)
    {
        ArgumentException.ThrowIfNullOrEmpty(prefab);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        CapturedPlacementPose pose = PlacementPoseCapture.Capture(scope, anchor, localOffset, rotationOffset);
        return scope.Bridge.InstantiateObject(scope, prefab, pose.Position, pose.Rotation, true);
    }

    /// @note count は root 数ではなく子孫を含む Entity 枠数。容量を予約する操作ではない。
    [ApiContract(Call = "read")]
    public bool CanCreate(int count = 1)
    {
        if (count < 0) throw new ArgumentOutOfRangeException(nameof(count));
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.CanCreate(scope, count);
    }

    /// @brief GameObject を破棄キューへ入れる。
    /// @param target 破棄する GameObject。null なら false。別シーンのものは InvalidOperationException。
    /// @param delay 破棄までの遅延 [s]。有限かつ非負。
    /// @return 受理されたら true。
    public bool Destroy(GameObject? target, float delay = 0f)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        if (!float.IsFinite(delay) || delay < 0f) throw new ArgumentOutOfRangeException(nameof(delay));
        if (target is null) return false;
        if (target.SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The target belongs to another scene.");
        return scope.Bridge.DestroyObject(scope, target.ObjectId, delay);
    }

    /// @note 全入力を検証してから固有対象を破棄キューへ要求する。null・失効・重複はスキップ数へ含める。
    public BatchResult DestroyMany(ReadOnlySpan<GameObject?> objects, float delay = 0f)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        if (!float.IsFinite(delay) || delay < 0f) return new BatchResult(BatchStatus.INVALID_ARGUMENT, objects.Length, 0, 0);
        foreach (GameObject? target in objects)
            if (target is not null && target.SceneLifetime != scope.SceneLifetime)
                return new BatchResult(BatchStatus.SCENE_MISMATCH, objects.Length, 0, 0);
        return scope.Bridge.DestroyObjects(scope, objects, delay);
    }
}
