/// @file    RuntimeComponentServices.cs
/// @brief   アニメーション・UI・経路・カメラ・音声・流速場の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
using System.Globalization;
using System.Text;
namespace Fbzz;

public enum RagdollProfile { MECH = 0, HUMANOID = 1 }
public enum UIEasing { LINEAR = 0, EASE_IN = 1, EASE_OUT = 2, EASE_IN_OUT = 3 }
public enum UITweenChannel { COLOR = 0, POSITION = 1, SCALE = 2, ROTATION = 3, FILL = 4, MATERIAL = 5 }
public enum PatrolMode { LOOP = 0, PING_PONG = 1 }
public enum SplineWrapMode { ONCE = 0, LOOP = 1, PING_PONG = 2 }
public enum FlowFieldType { UNIFORM = 0, SINK = 1, SOURCE = 2, VORTEX = 3, CURL = 4, LEGACY_DRAG = 5, BAKED = 6 }
public enum MotionWarpPointMode { CAPTURED = 0, LIVE = 1 }

internal static class RuntimeComponentValue
{
    internal static T ReadEnum<T>(NativeServiceResult result) where T : struct, Enum
    {
        T value = (T)Enum.ToObject(typeof(T), result.Int32);
        return Enum.IsDefined(value) ? value : throw new InvalidOperationException("Invalid native Component enum response.");
    }
    internal static int EnumValue<T>(T value) where T : struct, Enum
    {
        if (!Enum.IsDefined(value)) throw new ArgumentOutOfRangeException(nameof(value));
        return Convert.ToInt32(value, CultureInfo.InvariantCulture);
    }
}

public sealed class MotionWarp : NativeComponent
{
    internal MotionWarp(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.MOTION_WARP, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(MotionWarpSelector.GET_ENABLED).Flag; set => Invoke(MotionWarpSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsWarping => Invoke(MotionWarpSelector.GET_IS_WARPING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float RemainingTime => Invoke(MotionWarpSelector.GET_REMAINING_TIME).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float RemainingDistance => Invoke(MotionWarpSelector.GET_REMAINING_DISTANCE).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "duration=s" }, ParameterCoordinates = new[] { "position=world" }, Failure = "nonpositive_duration_or_nonfinite_input_throws; expired_row_or_scope_throws")]
    public void WarpTo(Vector3 position, float duration) => Invoke(MotionWarpSelector.WARP_TO, values: [position.X, position.Y, position.Z, duration]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "duration=s" }, ParameterCoordinates = new[] { "position=world", "rotation=world" }, Summary = "Starts position and rotation correction using a finite nondegenerate normalized pose.")]
    public void WarpToPose(Vector3 position, Quaternion rotation, float duration) => Invoke(MotionWarpSelector.WARP_TO_POSE, values: [position.X, position.Y, position.Z, rotation.X, rotation.Y, rotation.Z, rotation.W, duration]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "weight=0_to_1" }, ParameterCoordinates = new[] { "weight=world_axes" })]
    public void SetAxisWeight(Vector3 weight) => Invoke(MotionWarpSelector.SET_AXIS_WEIGHT, values: [weight.X, weight.Y, weight.Z]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "metersPerSecond=m/s" }, Summary = "Sets a nonnegative correction speed limit; zero is unlimited.")]
    public void SetMaxSpeed(float metersPerSecond) => Invoke(MotionWarpSelector.SET_MAX_SPEED, values: [metersPerSecond]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Cancel() => Invoke(MotionWarpSelector.CANCEL);
    /// @note 通常の数値WarpToはこの接続を保持し、進行中warpの入力だけを数値へ切り替える。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "exact_current_scene_entity", Summary = "Configures a TargetPoint without starting or resetting a warp. Null explicitly clears the reference. Live targets must be outside the owner's hierarchy.", Failure = "expired_foreign_scene_nonmarker_invalid_mode_or_live_descendant_throws_without_changes")]
    public void SetTargetPoint(GameObject? target, MotionWarpPointMode mode = MotionWarpPointMode.CAPTURED)
        => Invoke(MotionWarpSelector.SET_TARGET_POINT, RuntimeComponentValue.EnumValue(mode), related: target);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, Summary = "Starts a warp from the configured point's world pose captured during the synchronous callback. Live refresh updates pose without restarting remaining time.", Failure = "missing_inactive_or_invalid_target_returns_false_without_changing_active_warp; nonpositive_duration_nonfinite_input_or_scope_throws")]
    public bool WarpToTarget(float duration) => Invoke(MotionWarpSelector.WARP_TO_TARGET, values: [duration]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Lifetime = "exact_current_scene_entity", Failure = "null_for_unconfigured_missing_or_nonmarker_reference")]
    public GameObject? TargetPoint => Invoke(MotionWarpSelector.GET_TARGET_POINT).GameObject;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public MotionWarpPointMode TargetPointMode => RuntimeComponentValue.ReadEnum<MotionWarpPointMode>(Invoke(MotionWarpSelector.GET_TARGET_POINT_MODE));
}

public sealed partial class IKSolver : NativeComponent
{
    internal IKSolver(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.IK_SOLVER, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(IKSolverSelector.GET_ENABLED).Flag; set => Invoke(IKSolverSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool HasChain(string targetName) => Invoke(IKSolverSelector.HAS_CHAIN, text: [targetName]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Failure = "missing_chain_returns_false")]
    public bool IsChainEnabled(string targetName) => Invoke(IKSolverSelector.GET_CHAIN_ENABLED, text: [targetName]).Flag;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "missing_chain_is_noop; empty_name_or_scope_throws")]
    public void SetChainEnabled(string targetName, bool enabled) => Invoke(IKSolverSelector.SET_CHAIN_ENABLED, enabled ? 1 : 0, text: [targetName]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "0_to_1", Failure = "missing_chain_returns_zero")]
    public float GetChainWeight(string targetName) => Invoke(IKSolverSelector.GET_CHAIN_WEIGHT, text: [targetName]).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Sets the named chain weight using native zero-to-one clamping.")]
    public void SetChainWeight(string targetName, float weight) => Invoke(IKSolverSelector.SET_CHAIN_WEIGHT, values: [weight], text: [targetName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetAllEnabled(bool enabled) => Invoke(IKSolverSelector.SET_ALL_ENABLED, enabled ? 1 : 0);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "exact_current_scene_entity", Summary = "Replaces a named chain's persistent target reference with a live current Scene object, including normal objects or bones. Null explicitly clears it; the chain label and world target offset are retained.", Failure = "missing_chain_is_noop; expired_foreign_scene_or_scope_throws_without_changes")]
    public void SetChainTarget(string targetName, GameObject? target) => Invoke(IKSolverSelector.SET_CHAIN_TARGET, text: [targetName], related: target);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "exact_current_scene_entity", Summary = "Replaces the pole reference of the chain selected by its unchanged targetName label. Null explicitly clears it; normal objects and bones are allowed.", Failure = "missing_chain_is_noop; expired_foreign_scene_or_scope_throws_without_changes")]
    public void SetChainPole(string targetName, GameObject? target) => Invoke(IKSolverSelector.SET_CHAIN_POLE, text: [targetName], related: target);
}

public enum RagdollDriveSpace { Parent = 0, World = 1 }

/// @brief Hz・減衰比・N・N·m。周波数または出力0は該当する駆動を停止する。
public struct RagdollDriveSettings
{
    public bool Enabled;
    public RagdollDriveSpace Space;
    public float LinearFrequency;
    public float AngularFrequency;
    public float LinearDampingRatio;
    public float AngularDampingRatio;
    public float MaxForce;
    public float MaxTorque;
    public float TargetVelocityMultiplier;
    public RagdollDriveSettings()
    {
        Enabled = true; Space = RagdollDriveSpace.Parent;
        LinearFrequency = 0; AngularFrequency = 4;
        LinearDampingRatio = 1; AngularDampingRatio = 1;
        MaxForce = 0; MaxTorque = 100; TargetVelocityMultiplier = 1;
    }
}

public sealed partial class Ragdoll : NativeComponent
{
    internal Ragdoll(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.RAGDOLL, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "fixed", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(RagdollSelector.GET_ENABLED).Flag; set => Invoke(RagdollSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsActive => Invoke(RagdollSelector.GET_IS_ACTIVE).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsStanding => Invoke(RagdollSelector.GET_IS_STANDING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "0_to_1")]
    public float Weight => Invoke(RagdollSelector.GET_WEIGHT).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float Deviation => Invoke(RagdollSelector.GET_DEVIATION).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string Status => Invoke(RagdollSelector.GET_STATUS).String;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int ParticleCount => Invoke(RagdollSelector.GET_PARTICLE_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int SaturatedJointCount => Invoke(RagdollSelector.GET_SATURATED_JOINT_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int LimitedJointCount => Invoke(RagdollSelector.GET_LIMITED_JOINT_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int ContactCount => Invoke(RagdollSelector.GET_CONTACT_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int UnmatchedBoneCount => Invoke(RagdollSelector.GET_UNMATCHED_BONE_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int RootCount => Invoke(RagdollSelector.GET_ROOT_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "holdSeconds=s", "maxWeight=0_to_1", "gravityScale=dimensionless" }, Summary = "Captures the current pose and starts passive ragdoll; zero hold continues until End.")]
    public void Begin(float holdSeconds = 0, float maxWeight = 1, float gravityScale = 1) => Invoke(RagdollSelector.BEGIN, values: [holdSeconds, maxWeight, gravityScale]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "holdSeconds=s" })]
    public void BeginActive(float holdSeconds = 0) => Invoke(RagdollSelector.BEGIN_ACTIVE, values: [holdSeconds]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed")]
    public void End() => Invoke(RagdollSelector.END);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "velocity=m/s" }, ParameterCoordinates = new[] { "velocity=world" })]
    public void Push(Vector3 velocity) => Invoke(RagdollSelector.PUSH, values: [velocity.X, velocity.Y, velocity.Z]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "origin=m", "velocity=m/s", "radius=m" }, ParameterCoordinates = new[] { "origin=world", "velocity=world" })]
    public void PushAt(Vector3 origin, Vector3 velocity, float radius) => Invoke(RagdollSelector.PUSH_AT, values: [origin.X, origin.Y, origin.Z, velocity.X, velocity.Y, velocity.Z, radius]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Selects a single root and nonnegative maximum depth; an empty name selects the skeleton root.")]
    public void SetRoot(string rootBoneName, int maxDepth = 0) => Invoke(RagdollSelector.SET_ROOT, maxDepth, text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Validates and stages every root, then replaces the recipe once. Empty input restores the skeleton root; transfer packets do not limit total roots or name length.", Failure = "invalid_names_depth_or_transfer_failure_preserves_previous_recipe")]
    public void SetRoots(ReadOnlySpan<string> rootBoneNames, int maxDepth = 0) => WriteNames(rootBoneNames, maxDepth, false);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "angularVelocity=rad/s" }, ParameterCoordinates = new[] { "angularVelocity=world" })]
    public void PushAngular(Vector3 angularVelocity) => Invoke(RagdollSelector.PUSH_ANGULAR, values: [angularVelocity.X, angularVelocity.Y, angularVelocity.Z]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "origin=m", "angularVelocity=rad/s", "radius=m" }, ParameterCoordinates = new[] { "origin=world", "angularVelocity=world" })]
    public void PushAngularAt(Vector3 origin, Vector3 angularVelocity, float radius) => Invoke(RagdollSelector.PUSH_ANGULAR_AT, values: [origin.X, origin.Y, origin.Z, angularVelocity.X, angularVelocity.Y, angularVelocity.Z, radius]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "gravity=m/s^2" })]
    public void SetGravity(float gravity) => Invoke(RagdollSelector.SET_GRAVITY, values: [gravity]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "blendIn=s", "blendOut=s" })]
    public void SetBlend(float blendIn, float blendOut) => Invoke(RagdollSelector.SET_BLEND, values: [blendIn, blendOut]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Sets native profile-relative drive and damping multipliers; falloff clamps to zero-to-one.")]
    public void SetMuscle(float stiffness, float falloff, float damping) => Invoke(RagdollSelector.SET_MUSCLE, values: [stiffness, falloff, damping]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "impactSlack=0_to_1", "recoverySeconds=s" })]
    public void SetRecovery(float impactSlack, float recoverySeconds) => Invoke(RagdollSelector.SET_RECOVERY, values: [impactSlack, recoverySeconds]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "distance=m" })]
    public void SetCollapse(float distance) => Invoke(RagdollSelector.SET_COLLAPSE, values: [distance]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "maxDistance=m", "maxDegrees=degree" })]
    public void SetStandingGuard(bool enabled, float maxDistance, float maxDegrees) => Invoke(RagdollSelector.SET_STANDING_GUARD, enabled ? 1 : 0, [maxDistance, maxDegrees]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed")]
    public void SetProfile(RagdollProfile profile) => Invoke(RagdollSelector.SET_PROFILE, RuntimeComponentValue.EnumValue(profile));
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Atomically replaces excluded bone branches after staging all valid names; empty input clears the exclusions.", Failure = "invalid_names_or_transfer_failure_preserves_previous_recipe")]
    public void SetExcludedBranches(ReadOnlySpan<string> rootBoneNames) => WriteNames(rootBoneNames, 0, true);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "scale=dimensionless", "sag=m", "tiltDegrees=degree" })]
    public void SetRootAnchor(float scale, float sag, float tiltDegrees) => Invoke(RagdollSelector.SET_ROOT_ANCHOR, values: [scale, sag, tiltDegrees]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed")]
    public void SetContacts(bool world, bool dynamic, bool self, bool whileActive) => Invoke(RagdollSelector.SET_CONTACTS, (world ? 1 : 0) | (dynamic ? 2 : 0) | (self ? 4 : 0) | (whileActive ? 8 : 0));
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", ParameterUnits = new[] { "offset=m" })]
    public void SetGroundPlane(bool enabled, float offset = 0) => Invoke(RagdollSelector.SET_GROUND_PLANE, enabled ? 1 : 0, [offset]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Selects a GUID or .ragdoll asset; empty restores the preset. Invalid reloads retain the previous valid definition.")]
    public void SetPhysicsAsset(string reference) => Invoke(RagdollSelector.SET_PHYSICS_ASSET, text: [reference]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Overrides a built body's animation drive. Frequencies are Hz, force N, torque N*m; zero disables that axis.", Failure = "missing_body_returns_false_and_preserves_settings")]
    public bool SetBodyDrive(string bone, RagdollDriveSettings settings) => Invoke(RagdollSelector.SET_BODY_DRIVE,
        (settings.Enabled ? 1 : 0) | (RuntimeComponentValue.EnumValue(settings.Space) << 1),
        [settings.LinearFrequency, settings.AngularFrequency, settings.LinearDampingRatio,
         settings.AngularDampingRatio, settings.MaxForce, settings.MaxTorque, settings.TargetVelocityMultiplier], [bone]).Flag;
    [ApiContract(RunModes = new[] { "Play" }, Call = "fixed", Summary = "Restores the selected profile drive or the authored drive if no profile is selected; returns false if the body is unavailable.")]
    public bool ClearBodyDrive(string bone) => Invoke(RagdollSelector.CLEAR_BODY_DRIVE, text: [bone]).Flag;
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

public sealed class SpringBone : NativeComponent
{
    internal SpringBone(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.SPRING_BONE, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(SpringBoneSelector.GET_ENABLED).Flag; set => Invoke(SpringBoneSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Creates a chain on the existing SpringBone row or updates its depth; new chains start with weight and force zero.")]
    public void EnsureChain(string rootBoneName, int maxDepth = 0) => Invoke(SpringBoneSelector.ENSURE_CHAIN, maxDepth, text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool HasChain(string rootBoneName) => Invoke(SpringBoneSelector.HAS_CHAIN, text: [rootBoneName]).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool IsChainEnabled(string rootBoneName) => Invoke(SpringBoneSelector.GET_CHAIN_ENABLED, text: [rootBoneName]).Flag;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetChainEnabled(string rootBoneName, bool enabled) => Invoke(SpringBoneSelector.SET_CHAIN_ENABLED, enabled ? 1 : 0, text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "0_to_1")]
    public float GetWeight(string rootBoneName) => Invoke(SpringBoneSelector.GET_WEIGHT, text: [rootBoneName]).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Missing named chains are unchanged; weight clamps to zero-to-one.")]
    public void SetWeight(string rootBoneName, float weight) => Invoke(SpringBoneSelector.SET_WEIGHT, values: [weight], text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "stiffness=0_to_1", "damping=0_to_1" })]
    public void SetSpring(string rootBoneName, float stiffness, float damping) => Invoke(SpringBoneSelector.SET_SPRING, values: [stiffness, damping], text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "degrees=degree" })]
    public void SetLimitAngle(string rootBoneName, float degrees) => Invoke(SpringBoneSelector.SET_LIMIT_ANGLE, values: [degrees], text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "radius=m" })]
    public void SetRadius(string rootBoneName, float radius) => Invoke(SpringBoneSelector.SET_RADIUS, values: [radius], text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "power=m/s^2" }, ParameterCoordinates = new[] { "direction=world" })]
    public void SetForce(string rootBoneName, Vector3 direction, float power) => Invoke(SpringBoneSelector.SET_FORCE, values: [direction.X, direction.Y, direction.Z, power], text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearForce(string rootBoneName) => Invoke(SpringBoneSelector.CLEAR_FORCE, text: [rootBoneName]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Drops inertia; the next native update rebuilds resting chain state.")]
    public void ResetAll() => Invoke(SpringBoneSelector.RESET_ALL);
}

public sealed class UIAnimator : NativeComponent
{
    internal UIAnimator(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.UI_ANIMATOR, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(UIAnimatorSelector.GET_ENABLED).Flag; set => Invoke(UIAnimatorSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(UIAnimatorSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=linear_rgba", "to=linear_rgba", "duration=s" })]
    public void PlayColor(Vector4 from, Vector4 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_COLOR, Options(easing, loop, pingPong), [from.X, from.Y, from.Z, from.W, to.X, to.Y, to.Z, to.W, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, ParameterCoordinates = new[] { "from=ui_local", "to=ui_local" })]
    public void PlayPosition(Vector2 from, Vector2 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_POSITION, Options(easing, loop, pingPong), [from.X, from.Y, to.X, to.Y, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=dimensionless", "to=dimensionless", "duration=s" })]
    public void PlayScale(Vector2 from, Vector2 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_SCALE, Options(easing, loop, pingPong), [from.X, from.Y, to.X, to.Y, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "fromDegrees=degree", "toDegrees=degree", "duration=s" })]
    public void PlayRotation(float fromDegrees, float toDegrees, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_ROTATION, Options(easing, loop, pingPong), [fromDegrees, toDegrees, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=0_to_1", "to=0_to_1", "duration=s" })]
    public void PlayFill(float from, float to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_FILL, Options(easing, loop, pingPong), [from, to, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, Summary = "Tweens an individual UIImage material override; the property declaration defines value units.")]
    public void PlayMaterialFloat(string property, float from, float to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_MATERIAL_FLOAT, Options(easing, loop, pingPong), [from, to, duration], [property]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "seconds=s" }, Summary = "Resets the common delay before calling a Play method.")]
    public void SetDelay(float seconds) => Invoke(UIAnimatorSelector.SET_DELAY, values: [seconds]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopAll() => Invoke(UIAnimatorSelector.STOP_ALL);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void Stop(UITweenChannel channel) => Invoke(UIAnimatorSelector.STOP_CHANNEL, RuntimeComponentValue.EnumValue(channel));
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopColor() => Stop(UITweenChannel.COLOR);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopPosition() => Stop(UITweenChannel.POSITION);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopScale() => Stop(UITweenChannel.SCALE);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopRotation() => Stop(UITweenChannel.ROTATION);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopFill() => Stop(UITweenChannel.FILL);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopMaterial() => Stop(UITweenChannel.MATERIAL);
    static int Options(UIEasing easing, bool loop, bool pingPong) => RuntimeComponentValue.EnumValue(easing) | (loop ? 4 : 0) | (pingPong ? 8 : 0);
}

public sealed class NavMeshPatrol : NativeComponent
{
    internal NavMeshPatrol(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.NAV_MESH_PATROL, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(NavMeshPatrolSelector.GET_ENABLED).Flag; set => Invoke(NavMeshPatrolSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int CurrentIndex => Invoke(NavMeshPatrolSelector.GET_CURRENT_INDEX).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int WaypointCount => Invoke(NavMeshPatrolSelector.GET_WAYPOINT_COUNT).Int32;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public PatrolMode Mode { get => RuntimeComponentValue.ReadEnum<PatrolMode>(Invoke(NavMeshPatrolSelector.GET_MODE)); set => Invoke(NavMeshPatrolSelector.SET_MODE, RuntimeComponentValue.EnumValue(value)); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "s")]
    public float WaitTime { get => Invoke(NavMeshPatrolSelector.GET_WAIT_TIME).Scalar; set => Invoke(NavMeshPatrolSelector.SET_WAIT_TIME, values: [value]); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearWaypoints() => Invoke(NavMeshPatrolSelector.CLEAR_WAYPOINTS);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m", "waitTime=s", "speed=m/s" }, ParameterCoordinates = new[] { "position=world" }, Summary = "Appends a waypoint; negative wait uses common wait, nonpositive speed uses Agent speed.")]
    public void AddWaypoint(Vector3 position, float waitTime = -1, float speed = -1) => Invoke(NavMeshPatrolSelector.ADD_WAYPOINT, values: [position.X, position.Y, position.Z, waitTime, speed]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "position=m" }, ParameterCoordinates = new[] { "position=world" }, Failure = "out_of_range_returns_false_without_changes")]
    public bool SetWaypoint(int index, Vector3 position) => Invoke(NavMeshPatrolSelector.SET_WAYPOINT, index, [position.X, position.Y, position.Z]).Flag;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Restart(int startIndex = 0) => Invoke(NavMeshPatrolSelector.RESTART, startIndex);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "m", Coordinate = "world", Failure = "out_of_range_returns_false_and_default_position")]
    public bool TryGetWaypoint(int index, out Vector3 position)
    {
        NativeServiceResult result = Invoke(NavMeshPatrolSelector.GET_WAYPOINT, index); position = default;
        if (!result.Flag) return false;
        position = result.Vector3; return true;
    }
}

public sealed class SplineFollower : NativeComponent
{
    internal SplineFollower(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.SPLINE_FOLLOWER, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(SplineFollowerSelector.GET_ENABLED).Flag; set => Invoke(SplineFollowerSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(SplineFollowerSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "m/s")]
    public float Speed { get => Invoke(SplineFollowerSelector.GET_SPEED).Scalar; set => Invoke(SplineFollowerSelector.SET_SPEED, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" }, Units = "0_to_1")]
    public float NormalizedPosition { get => Invoke(SplineFollowerSelector.GET_NORMALIZED_POSITION).Scalar; set => Invoke(SplineFollowerSelector.SET_NORMALIZED_POSITION, values: [value]); }
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Restarts at zero or one according to Reverse, otherwise continues current progress.")]
    public void Play(bool restart = false) => Invoke(SplineFollowerSelector.PLAY, restart ? 1 : 0);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void Pause() => Invoke(SplineFollowerSelector.PAUSE);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public SplineWrapMode WrapMode { get => RuntimeComponentValue.ReadEnum<SplineWrapMode>(Invoke(SplineFollowerSelector.GET_WRAP_MODE)); set => Invoke(SplineFollowerSelector.SET_WRAP_MODE, RuntimeComponentValue.EnumValue(value)); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool OrientToPath { get => Invoke(SplineFollowerSelector.GET_ORIENT_TO_PATH).Flag; set => Invoke(SplineFollowerSelector.SET_ORIENT_TO_PATH, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Reverse { get => Invoke(SplineFollowerSelector.GET_REVERSE).Flag; set => Invoke(SplineFollowerSelector.SET_REVERSE, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Lifetime = "exact_current_scene_entity")]
    public GameObject? SplineObject => Invoke(SplineFollowerSelector.GET_SPLINE_OBJECT).GameObject;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Binds an existing native Spline row in the current Scene; null clears the reference.")]
    public void BindSpline(GameObject? splineObject) => Invoke(SplineFollowerSelector.BIND_SPLINE, related: splineObject);
}

public readonly struct CameraShakeSettings
{
    internal CameraShakeSettings(NativeServiceResult result)
    {
        if (result.ValueCount != 5) throw new InvalidOperationException("Invalid native CameraShake settings response.");
        Amplitude = result.Value(0); RotationAmplitudeDegrees = result.Value(1); Frequency = result.Value(2); Duration = result.Value(3); FalloffPower = result.Value(4);
    }
    public float Amplitude { get; }
    public float RotationAmplitudeDegrees { get; }
    public float Frequency { get; }
    public float Duration { get; }
    public float FalloffPower { get; }
}
public sealed class CameraShake : NativeComponent
{
    internal CameraShake(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.CAMERA_SHAKE, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(CameraShakeSelector.GET_ENABLED).Flag; set => Invoke(CameraShakeSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(CameraShakeSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "s")]
    public float Elapsed => Invoke(CameraShakeSelector.GET_ELAPSED).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "amplitude=m", "duration=s" }, Summary = "Starts native deterministic shake, resetting elapsed; negative amplitude and duration clamp to zero.")]
    public void Play(float amplitude, float duration, int seed = 1) => Invoke(CameraShakeSelector.PLAY, seed, [amplitude, duration]);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Stops playback; CameraRigSystem restores the previously applied offset on its next update.")]
    public void Stop() => Invoke(CameraShakeSelector.STOP);
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "rotationAmplitudeDegrees=degree", "frequency=1/s", "falloffPower=dimensionless" })]
    public void Configure(float rotationAmplitudeDegrees, float frequency, float falloffPower) => Invoke(CameraShakeSelector.CONFIGURE, values: [rotationAmplitudeDegrees, frequency, falloffPower]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public CameraShakeSettings Settings => new(Invoke(CameraShakeSelector.GET_SETTINGS));
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public int Seed => Invoke(CameraShakeSelector.GET_SEED).Int32;
}

public sealed class VirtualCamera : NativeComponent
{
    internal VirtualCamera(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.VIRTUAL_CAMERA, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(VirtualCameraSelector.GET_ENABLED).Flag; set => Invoke(VirtualCameraSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsActive => Invoke(VirtualCameraSelector.GET_IS_ACTIVE).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public int Priority { get => Invoke(VirtualCameraSelector.GET_PRIORITY).Int32; set => Invoke(VirtualCameraSelector.SET_PRIORITY, value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "degree", Summary = "Vertical field of view, clamped to 1 through 179 degrees.")]
    public float FieldOfView { get => Invoke(VirtualCameraSelector.GET_FIELD_OF_VIEW).Scalar; set => Invoke(VirtualCameraSelector.SET_FIELD_OF_VIEW, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "s")]
    public float BlendInTime { get => Invoke(VirtualCameraSelector.GET_BLEND_IN_TIME).Scalar; set => Invoke(VirtualCameraSelector.SET_BLEND_IN_TIME, values: [value]); }
}

public sealed class AudioMixerSend : NativeComponent
{
    internal AudioMixerSend(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.AUDIO_MIXER_SEND, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(AudioMixerSendSelector.GET_ENABLED).Flag; set => Invoke(AudioMixerSendSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public string Bus => Invoke(AudioMixerSendSelector.GET_BUS).String;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "0_to_1")]
    public float Level => Invoke(AudioMixerSendSelector.GET_LEVEL).Scalar;
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "level=0_to_1" }, Summary = "Changes the auxiliary bus and native clamped send level together; main source volume is unchanged.")]
    public void Set(string bus, float level) => Invoke(AudioMixerSendSelector.SET_SEND, values: [level], text: [bus]);
}

public sealed class FlowField : NativeComponent
{
    internal FlowField(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.FLOW_FIELD, lifetimeToken) { }
    /// @note 先頭の流れを操作する。空のリストは診断し暗黙に追加しない。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(FlowFieldSelector.GET_ENABLED).Flag; set => Invoke(FlowFieldSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Summary = "Reads all native field types; assignment accepts Uniform through Curl. Baked and legacy Drag are authored-only.")]
    public FlowFieldType Type
    {
        get => RuntimeComponentValue.ReadEnum<FlowFieldType>(Invoke(FlowFieldSelector.GET_TYPE));
        set { int type = RuntimeComponentValue.EnumValue(value); if (type > 4) throw new ArgumentOutOfRangeException(nameof(value)); Invoke(FlowFieldSelector.SET_TYPE, type); }
    }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Units = "m/s_or_baked_dimensionless_scale")]
    public float Speed { get => Invoke(FlowFieldSelector.GET_SPEED).Scalar; set => Invoke(FlowFieldSelector.SET_SPEED, values: [value]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "m")]
    public float Radius => Invoke(FlowFieldSelector.GET_RADIUS).Scalar;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "radius=m", "falloffPower=dimensionless" }, Summary = "Nonpositive radius removes distance attenuation; falloff clamps to at least 0.01.")]
    public void SetRadius(float radius, float falloffPower = 2) => Invoke(FlowFieldSelector.SET_RADIUS, values: [radius, falloffPower]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Coordinate = "component_local_direction")]
    public Vector3 Direction { get => Invoke(FlowFieldSelector.GET_DIRECTION).Vector3; set => Invoke(FlowFieldSelector.SET_DIRECTION, values: [value.X, value.Y, value.Z]); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Summary = "Returns native noise frequency and scroll speed.")]
    public Vector2 GetTurbulence() => Invoke(FlowFieldSelector.GET_TURBULENCE).Vector2;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "frequency=1/m", "speed=noise_scroll/s" })]
    public void SetTurbulence(float frequency, float speed) => Invoke(FlowFieldSelector.SET_TURBULENCE, values: [frequency, speed]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", Summary = "Reads first-force channels; writes the full uint32 mask to every force as native FlowField does.")]
    public uint Channels { get => checked((uint)Invoke(FlowFieldSelector.GET_CHANNELS).Integer); set => Invoke(FlowFieldSelector.SET_CHANNELS, value); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Units = "count")]
    public int ForceCount => Invoke(FlowFieldSelector.GET_FORCE_COUNT).Int32;
}
