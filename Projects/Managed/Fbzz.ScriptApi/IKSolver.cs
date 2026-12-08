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

/// @brief 複数の IK チェーンをまとめて解く IKSolver の型付き facade。チェーンは targetName のラベルで指定する。
public sealed partial class IKSolver : NativeComponent
{
    internal IKSolver(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.IK_SOLVER, lifetimeToken) { }
    /// @brief すべての IK チェーンを評価対象にするか。書き込みは Play 中だけ。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(IKSolverSelector.GET_ENABLED).Flag; set => Invoke(IKSolverSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 指定した名前の IK チェーンがあるか。
    /// @param targetName チェーンを識別するラベル。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool HasChain(string targetName) => Invoke(IKSolverSelector.HAS_CHAIN, text: [targetName]).Flag;
    /// @brief 指定したチェーンが有効か。チェーンが無ければ false。
    /// @param targetName チェーンを識別するラベル。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Failure = "missing_chain_returns_false")]
    public bool IsChainEnabled(string targetName) => Invoke(IKSolverSelector.GET_CHAIN_ENABLED, text: [targetName]).Flag;
    /// @brief 指定したチェーンの有効・無効を切り替える。チェーンが無ければ何もしない。Play 中だけ呼べる。
    /// @param targetName チェーンを識別するラベル。空文字は例外になる。
    /// @param enabled true で有効。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Failure = "missing_chain_is_noop; empty_name_or_scope_throws")]
    public void SetChainEnabled(string targetName, bool enabled) => Invoke(IKSolverSelector.SET_CHAIN_ENABLED, enabled ? 1 : 0, text: [targetName]);
    /// @brief 指定したチェーンの重み (元のアニメーション姿勢へ IK の結果を混ぜる割合、0 から 1) を返す。チェーンが無ければ 0。
    /// @param targetName チェーンを識別するラベル。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "0_to_1", Failure = "missing_chain_returns_zero")]
    public float GetChainWeight(string targetName) => Invoke(IKSolverSelector.GET_CHAIN_WEIGHT, text: [targetName]).Scalar;
    /// @brief 指定したチェーンの重みを設定する。Play 中だけ呼べる。
    /// @param targetName チェーンを識別するラベル。
    /// @param weight 重み。0 から 1 に丸められる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Sets the named chain weight using native zero-to-one clamping.")]
    public void SetChainWeight(string targetName, float weight) => Invoke(IKSolverSelector.SET_CHAIN_WEIGHT, values: [weight], text: [targetName]);
    /// @brief すべてのチェーンの有効・無効をまとめて切り替える。Play 中だけ呼べる。
    /// @param enabled true で有効。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetAllEnabled(bool enabled) => Invoke(IKSolverSelector.SET_ALL_ENABLED, enabled ? 1 : 0);
    /// @brief 指定したチェーンの目標を、現在のシーンのオブジェクト (通常のオブジェクトや骨) へ差し替える。null で目標を外す。ラベルと目標のワールドオフセットは変わらない。Play 中だけ呼べる。
    /// @param targetName チェーンを識別するラベル。チェーンが無ければ何もしない。
    /// @param target 新しい目標。現在のシーンのオブジェクトであること。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "exact_current_scene_entity", Summary = "Replaces a named chain's persistent target reference with a live current Scene object, including normal objects or bones. Null explicitly clears it; the chain label and world target offset are retained.", Failure = "missing_chain_is_noop; expired_foreign_scene_or_scope_throws_without_changes")]
    public void SetChainTarget(string targetName, GameObject? target) => Invoke(IKSolverSelector.SET_CHAIN_TARGET, text: [targetName], related: target);
    /// @brief 指定したチェーンの曲げる方向を決めるポールを差し替える。null でポールを外す。Play 中だけ呼べる。
    /// @param targetName チェーンを識別するラベル。チェーンが無ければ何もしない。
    /// @param target 新しいポール。通常のオブジェクトと骨を指定できる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Lifetime = "exact_current_scene_entity", Summary = "Replaces the pole reference of the chain selected by its unchanged targetName label. Null explicitly clears it; normal objects and bones are allowed.", Failure = "missing_chain_is_noop; expired_foreign_scene_or_scope_throws_without_changes")]
    public void SetChainPole(string targetName, GameObject? target) => Invoke(IKSolverSelector.SET_CHAIN_POLE, text: [targetName], related: target);
}
