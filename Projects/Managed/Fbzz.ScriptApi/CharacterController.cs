/// @file    CharacterController.cs
/// @brief   自作剛体を操作する CharacterController の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @brief 接地判定・ジャンプ・水平移動をエンジン側に集約する CharacterController の型付き facade。同じ GameObject に有効な RigidBody が必要で、状態を変える操作は FixedUpdate だけが呼べる。
/// @note 自作剛体を操作する。速度は world m/s、Jump impulse は N s。変更は FixedUpdate、接地登録は物理 callback も許可する。
public sealed class CharacterController : NativeComponent
{
    internal CharacterController(GameObject owner, ulong lifetimeToken = 0) : base(owner, 10, lifetimeToken) { }
    /// @brief 接地・速度を操作する selector を呼ぶ。状態を変える selector は FixedUpdate だけが呼べる。
    /// @note 接地の登録 (REGISTER_GROUND_CONTACT) だけは、物理の接触通知からも呼べる。
    NativeServiceResult Call(CharacterControllerSelector selector, long integer = 0, ReadOnlySpan<float> values = default)
    {
        ScriptCallback callback = Scope().Callback;
        bool contact = callback >= ScriptCallback.ON_COLLISION_ENTER && callback <= ScriptCallback.ON_TRIGGER_EXIT;
        ManagedServiceSelectors.Describe(selector, out _, out _, out bool read);
        if (!read && callback != ScriptCallback.FIXED_UPDATE && !(selector == CharacterControllerSelector.REGISTER_GROUND_CONTACT && contact))
            throw new InvalidOperationException("Character changes require FixedUpdate; contact registration also accepts physics callbacks.");
        return Invoke(selector, integer, values);
    }
    /// @brief 現在の剛体の速度から接地とジャンプの状態を更新する。FixedUpdate の先頭で 1 回呼ぶ。
    /// @param deltaSeconds 前回の更新からの経過時間 [s]。有限で 0 以上。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "deltaSeconds=s" }, Summary = "Updates grounding and jump state from the current rigid body velocity; call once at the beginning of FixedUpdate.", Failure = "requires_enabled_RigidBody_and_finite_state; finite_nonnegative_delta_required; failure_leaves_body_and_controller_unchanged")]
    public void Tick(float deltaSeconds) => Call(CharacterControllerSelector.TICK, values: [deltaSeconds]);
    /// @brief 力積を加えてジャンプし、接地状態を空中へ移す。爆発など任意方向の力積にも使える。
    /// @param impulse ワールド座標の力積 [N*s]。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "impulse=N*s" }, ParameterCoordinates = new[] { "impulse=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void Jump(Vector3 impulse) => Call(CharacterControllerSelector.JUMP, values: [impulse.X, impulse.Y, impulse.Z]);
    /// @brief 質量を意識せず、目標の上向き速度になるようジャンプする。
    /// @param verticalSpeed 目標の上向き速度 [m/s] (ワールド座標)。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "verticalSpeed=m/s" }, ParameterCoordinates = new[] { "verticalSpeed=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void JumpAtVelocity(float verticalSpeed) => Call(CharacterControllerSelector.JUMP_AT_VELOCITY, values: [verticalSpeed]);
    /// @brief 水平 (X, Z) の速度だけを設定する。Y 速度は重力・ジャンプ・物理解決に任せる。
    /// @param velocity ワールド座標の速度 [m/s]。Y 成分は使われない。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "velocity=m/s" }, ParameterCoordinates = new[] { "velocity=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void SetHorizontalVelocity(Vector3 velocity) => Call(CharacterControllerSelector.SET_HORIZONTAL_VELOCITY, values: [velocity.X, velocity.Y, velocity.Z]);
    /// @brief 水平 (X, Z) の速度だけに加算する。Y 速度は変えない。
    /// @param velocity 加えるワールド座標の速度 [m/s]。Y 成分は使われない。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "velocity=m/s" }, ParameterCoordinates = new[] { "velocity=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void AddHorizontalVelocity(Vector3 velocity) => Call(CharacterControllerSelector.ADD_HORIZONTAL_VELOCITY, values: [velocity.X, velocity.Y, velocity.Z]);
    /// @brief 水平速度を目標の速度へ向けて補間する。接触している面へ向かう成分は取り除かれる。
    /// @param desiredVelocity 目標の水平速度 [m/s] (ワールド座標)。Y 成分はジャンプの指示にならない。
    /// @param deltaSeconds 補間に使う経過時間 [s]。
    /// @param acceleration 加速の割合 [m/s^2]。負なら加速側は即時に目標へ設定する。
    /// @param deceleration 減速の割合 [m/s^2]。負なら減速側は即時に目標へ設定する。
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "desiredVelocity=m/s", "deltaSeconds=s", "acceleration=m/s^2", "deceleration=m/s^2" }, ParameterCoordinates = new[] { "desiredVelocity=world" }, ParameterHelp = new[] { "desiredVelocity=Desired horizontal velocity; the Y component is not a jump command.", "acceleration=Negative values use the component configured acceleration.", "deceleration=Negative values use the component configured deceleration." }, Summary = "Moves horizontal velocity towards the requested velocity using acceleration and deceleration; preserves vertical motion.", Failure = "requires_enabled_RigidBody_and_finite_state; finite_nonnegative_delta_required; failure_leaves_body_and_controller_unchanged")]
    public void Move(Vector3 desiredVelocity, float deltaSeconds, float acceleration = -1f, float deceleration = -1f) => Call(CharacterControllerSelector.MOVE, values: [desiredVelocity.X, desiredVelocity.Y, desiredVelocity.Z, deltaSeconds, acceleration, deceleration]);
    /// @brief 剛体の現在の速度 [m/s] (ワールド座標) を返す。
    [ApiContract(Call = "read")]
    public Vector3 GetVelocity() => Call(CharacterControllerSelector.GET_VELOCITY).Vector3;
    /// @brief 剛体の現在の水平方向の速度 [m/s] (ワールド座標) を返す。
    [ApiContract(Call = "read")]
    public Vector3 GetHorizontalVelocity() => Call(CharacterControllerSelector.GET_HORIZONTAL_VELOCITY).Vector3;
    /// @brief 接地しているか。
    [ApiContract(Call = "read")]
    public bool IsGrounded() => Call(CharacterControllerSelector.IS_GROUNDED).Flag;
    /// @brief Animator の VerticalSpeed に渡す用の計算済みの縦速度 [m/s] を返す。接地中と、意図しない上昇は 0 に丸められる。
    [ApiContract(Call = "read")]
    public float GetVerticalSpeed() => Call(CharacterControllerSelector.GET_VERTICAL_SPEED).Scalar;
    /// @brief 最後に検出した歩ける面の法線 (単位ベクトル) を返す。
    [ApiContract(Call = "read")]
    public Vector3 GetGroundNormal() => Call(CharacterControllerSelector.GET_GROUND_NORMAL).Vector3;
    /// @brief 接地判定を自動判定から外し、常に接地している状態に固定する。梯子・飛行などの特殊な移動用。UseAutomaticGrounding で戻る。
    /// @param normal 接地面の法線。長さが 0 に近い場合は上方向になる。
    [ApiContract(Call = "fixed")]
    public void ForceGrounded(Vector3 normal) => Call(CharacterControllerSelector.FORCE_GROUNDED, values: [normal.X, normal.Y, normal.Z]);
    /// @brief 接地面の法線を上方向として、常に接地している状態に固定する。
    [ApiContract(Call = "fixed")]
    public void ForceGrounded() => ForceGrounded(Vector3.UP);
    /// @brief 接地判定を自動判定から外し、常に空中にいる状態に固定する。UseAutomaticGrounding で戻る。
    [ApiContract(Call = "fixed")]
    public void ForceAirborne() => Call(CharacterControllerSelector.FORCE_AIRBORNE);
    /// @brief 接地判定を接触からの自動判定へ戻す。
    [ApiContract(Call = "fixed")]
    public void UseAutomaticGrounding() => Call(CharacterControllerSelector.USE_AUTOMATIC_GROUNDING);
    /// @brief コントローラーの更新を有効・無効にする。無効の間は接地せず、移動の操作は何もしない。
    /// @param enabled true で有効。
    [ApiContract(Call = "fixed")]
    public void SetEnabled(bool enabled) => Call(CharacterControllerSelector.SET_ENABLED, enabled ? 1 : 0);
    /// @brief コントローラーが有効か。
    [ApiContract(Call = "read")]
    public bool IsEnabled() => Call(CharacterControllerSelector.IS_ENABLED).Flag;
    /// @brief 衝突相手の面を接地の候補として登録する。法線が歩ける面の傾きなら接地と記録される。FixedUpdate と物理の接触通知から呼べる。
    /// @param collision 登録する接触。法線が有限であること。
    [ApiContract(Failure = "only_FixedUpdate_or_physics_notification; finite_contact_normal_required", Call = "physics")]
    public void RegisterGroundContact(Collision collision) => Call(CharacterControllerSelector.REGISTER_GROUND_CONTACT, values: [collision.Normal.X, collision.Normal.Y, collision.Normal.Z]);
}
