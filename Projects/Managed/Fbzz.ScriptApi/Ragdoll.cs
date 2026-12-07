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

public enum RagdollProfile { MECH = 0, HUMANOID = 1 }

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
