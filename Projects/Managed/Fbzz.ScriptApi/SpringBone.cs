/// @file    SpringBone.cs
/// @brief   SpringBone の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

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
