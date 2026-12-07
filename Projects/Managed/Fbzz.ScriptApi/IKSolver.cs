/// @file    IKSolver.cs
/// @brief   IKSolver の型付き Component facade。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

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
