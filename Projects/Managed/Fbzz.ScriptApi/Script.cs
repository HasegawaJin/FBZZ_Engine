/// @file    Script.cs
/// @brief   Script 基底型。同期 lifecycle callback だけを override する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
namespace Fbzz;

/// @brief Override only the synchronous lifecycle callbacks needed by this Script.
public abstract partial class Script : Component
{
    static readonly ScriptGizmos s_gizmos = new();
    /// @brief デバッグ用 Gizmo 描画サービス。全 Script で共有する。
    public ScriptGizmos Gizmos => s_gizmos;
    /// @brief 時間サービス。DeltaSeconds を提供する。
    public ScriptTime Time => RequireBinding().Time;
    /// @brief 入力サービス。キー・ボタン・軸・振動を扱う。
    public ScriptInput Input => RequireBinding().Input;
    /// @brief Scene サービス。GameObject の生成・破棄を扱う。
    public ScriptScene Scene => RequireBinding().Scene;
    /// @brief GameObject の検索・一括操作サービス。
    public ScriptObjects Objects => RequireBinding().Objects;
    /// @brief 物理サービス。レイキャストなどの問い合わせを扱う。
    public ScriptPhysics Physics => RequireBinding().Physics;
    /// @brief アプリケーション制御サービス。
    public ScriptApplication App => RequireBinding().App;
    /// @brief セーブデータサービス。
    public ScriptSave Save => RequireBinding().Save;
    /// @brief 設定サービス。
    public ScriptConfig Config => RequireBinding().Config;
    /// @brief 描画設定サービス。
    public ScriptRender Render => RequireBinding().Render;
    /// @brief ディスプレイ設定サービス。
    public ScriptDisplay Display => RequireBinding().Display;
    /// @brief アセット参照サービス。
    public ScriptAssets Assets => RequireBinding().Assets;
    /// @brief カーソルサービス。表示・移動制限の要求を登録する。
    [ApiContract(Read = "subscription")]
    public ScriptCursor Cursor => RequireBinding().Cursor;
    /// @brief この Script の GameObject に属するオーディオサービス。
    public ScriptAudio Audio => GameObject.Audio;
    /// @brief この Script の GameObject に属する UI サービス。
    public UI UI => GameObject.UI;
    /// @brief バックグラウンドのジョブサービス。
    [ApiContract(Read = "subscription")]
    public ScriptJobs Jobs => RequireBinding().Jobs;
    /// @brief この Script のイベント購読サービス。Connect で購読を登録できる。
    [ApiContract(Read = "subscription", Summary = "Gets this script event service; Connect may use it to register subscriptions.")]
    public ScriptEvents Events => RequireBinding().Events;
    /// @brief データアセットサービス。
    public ScriptDataAssets DataAssets => RequireBinding().DataAssets;

    /// @brief Prefab を、anchor のワールド姿勢で 1 つ生成する。Play 中のみ。
    /// @param prefab Prefab の参照。
    /// @param anchor 生成位置の基準にする生きている GameObject。同期 callback 内で姿勢を取る。
    /// @return 生成した GameObject。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "anchor_exact_current_scene_entity; spawned_object_has_independent_lifetime", Summary = "Instantiates one prefab root at a live anchor's world pose captured within the synchronous callback. Later anchor changes do not move the spawned object.", Failure = "missing_prefab_or_capacity_returns_null; expired_foreign_scene_anchor_or_scope_throws_before_creation")]
    public GameObject? InstantiateAt(string prefab, GameObject anchor) => Scene.InstantiateAt(prefab, anchor);
    /// @brief Prefab を、anchor の姿勢にローカルのずれを足して生成する。Play 中のみ。
    /// @param prefab Prefab の参照。
    /// @param anchor 基準にする GameObject。
    /// @param localOffset anchor のローカル軸でのずれ [m]。ワールドスケールの符号を含む。
    /// @return 生成した GameObject。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "localOffset=m" }, ParameterCoordinates = new[] { "localOffset=anchor_local_axes_with_signed_world_scale" }, Summary = "Captures the anchor pose with a local offset transformed by the Engine's accumulated signed world scale and rotation; the spawned object does not follow the anchor.", Failure = "missing_prefab_or_capacity_returns_null; invalid_offset_expired_foreign_scene_anchor_or_scope_throws_before_creation")]
    public GameObject? InstantiateAt(string prefab, GameObject anchor, Vector3 localOffset) => Scene.InstantiateAt(prefab, anchor, localOffset);
    /// @brief Prefab を、anchor の姿勢にローカルのずれと回転を足して生成する。Play 中のみ。
    /// @param prefab Prefab の参照。
    /// @param anchor 基準にする GameObject。
    /// @param localOffset anchor のローカル軸でのずれ [m]。
    /// @param rotationOffset anchor の向きに掛ける回転。
    /// @return 生成した GameObject。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "localOffset=m", "rotationOffset=unit_quaternion_xyzw" }, ParameterCoordinates = new[] { "localOffset=anchor_local_axes_with_signed_world_scale", "rotationOffset=anchor_local_rotation" }, Summary = "Captures position and anchorWorldRotation * rotationOffset during the synchronous callback; the spawned object keeps its independent pose.", Failure = "missing_prefab_or_capacity_returns_null; nonfinite_or_nonunit_offset_expired_foreign_scene_anchor_or_scope_throws_before_creation")]
    public GameObject? InstantiateAt(string prefab, GameObject anchor, Vector3 localOffset, Quaternion rotationOffset)
        => Scene.InstantiateAt(prefab, anchor, localOffset, rotationOffset);
}
