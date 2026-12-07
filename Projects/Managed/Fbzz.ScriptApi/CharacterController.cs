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
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "deltaSeconds=s" }, Summary = "Updates grounding and jump state from the current rigid body velocity; call once at the beginning of FixedUpdate.", Failure = "requires_enabled_RigidBody_and_finite_state; finite_nonnegative_delta_required; failure_leaves_body_and_controller_unchanged")]
    public void Tick(float deltaSeconds) => Call(CharacterControllerSelector.TICK, values: [deltaSeconds]);
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "impulse=N*s" }, ParameterCoordinates = new[] { "impulse=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void Jump(Vector3 impulse) => Call(CharacterControllerSelector.JUMP, values: [impulse.X, impulse.Y, impulse.Z]);
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "verticalSpeed=m/s" }, ParameterCoordinates = new[] { "verticalSpeed=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void JumpAtVelocity(float verticalSpeed) => Call(CharacterControllerSelector.JUMP_AT_VELOCITY, values: [verticalSpeed]);
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "velocity=m/s" }, ParameterCoordinates = new[] { "velocity=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void SetHorizontalVelocity(Vector3 velocity) => Call(CharacterControllerSelector.SET_HORIZONTAL_VELOCITY, values: [velocity.X, velocity.Y, velocity.Z]);
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "velocity=m/s" }, ParameterCoordinates = new[] { "velocity=world" }, Failure = "requires_enabled_RigidBody_and_finite_state; invalid_input_or_scope_throws_without_partial_changes")]
    public void AddHorizontalVelocity(Vector3 velocity) => Call(CharacterControllerSelector.ADD_HORIZONTAL_VELOCITY, values: [velocity.X, velocity.Y, velocity.Z]);
    [ApiContract(Call = "fixed", ParameterUnits = new[] { "desiredVelocity=m/s", "deltaSeconds=s", "acceleration=m/s^2", "deceleration=m/s^2" }, ParameterCoordinates = new[] { "desiredVelocity=world" }, ParameterHelp = new[] { "desiredVelocity=Desired horizontal velocity; the Y component is not a jump command.", "acceleration=Negative values use the component configured acceleration.", "deceleration=Negative values use the component configured deceleration." }, Summary = "Moves horizontal velocity towards the requested velocity using acceleration and deceleration; preserves vertical motion.", Failure = "requires_enabled_RigidBody_and_finite_state; finite_nonnegative_delta_required; failure_leaves_body_and_controller_unchanged")]
    public void Move(Vector3 desiredVelocity, float deltaSeconds, float acceleration = -1f, float deceleration = -1f) => Call(CharacterControllerSelector.MOVE, values: [desiredVelocity.X, desiredVelocity.Y, desiredVelocity.Z, deltaSeconds, acceleration, deceleration]);
    [ApiContract(Call = "read")]
    public Vector3 GetVelocity() => Call(CharacterControllerSelector.GET_VELOCITY).Vector3;
    [ApiContract(Call = "read")]
    public Vector3 GetHorizontalVelocity() => Call(CharacterControllerSelector.GET_HORIZONTAL_VELOCITY).Vector3;
    [ApiContract(Call = "read")]
    public bool IsGrounded() => Call(CharacterControllerSelector.IS_GROUNDED).Flag;
    [ApiContract(Call = "read")]
    public float GetVerticalSpeed() => Call(CharacterControllerSelector.GET_VERTICAL_SPEED).Scalar;
    [ApiContract(Call = "read")]
    public Vector3 GetGroundNormal() => Call(CharacterControllerSelector.GET_GROUND_NORMAL).Vector3;
    [ApiContract(Call = "fixed")]
    public void ForceGrounded(Vector3 normal) => Call(CharacterControllerSelector.FORCE_GROUNDED, values: [normal.X, normal.Y, normal.Z]);
    [ApiContract(Call = "fixed")]
    public void ForceGrounded() => ForceGrounded(Vector3.UP);
    [ApiContract(Call = "fixed")]
    public void ForceAirborne() => Call(CharacterControllerSelector.FORCE_AIRBORNE);
    [ApiContract(Call = "fixed")]
    public void UseAutomaticGrounding() => Call(CharacterControllerSelector.USE_AUTOMATIC_GROUNDING);
    [ApiContract(Call = "fixed")]
    public void SetEnabled(bool enabled) => Call(CharacterControllerSelector.SET_ENABLED, enabled ? 1 : 0);
    [ApiContract(Call = "read")]
    public bool IsEnabled() => Call(CharacterControllerSelector.IS_ENABLED).Flag;
    [ApiContract(Failure = "only_FixedUpdate_or_physics_notification; finite_contact_normal_required", Call = "physics")]
    public void RegisterGroundContact(Collision collision) => Call(CharacterControllerSelector.REGISTER_GROUND_CONTACT, values: [collision.Normal.X, collision.Normal.Y, collision.Normal.Z]);
}
