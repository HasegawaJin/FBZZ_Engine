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

/// @brief 骨の連なり (チェーン) を揺らす SpringBone の型付き facade。チェーンは根の骨の名前で指す。書き込みは Play 中のみ。
public sealed class SpringBone : NativeComponent
{
    internal SpringBone(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.SPRING_BONE, lifetimeToken) { }
    /// @brief SpringBone の処理を進めるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Enabled { get => Invoke(SpringBoneSelector.GET_ENABLED).Flag; set => Invoke(SpringBoneSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief 根の骨からのチェーンを作る。すでにあれば深さだけを更新する。新しいチェーンの重みと力は 0 から始まる。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    /// @param maxDepth 根から何段まで含めるか。0 なら葉まで。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Creates a chain on the existing SpringBone row or updates its depth; new chains start with weight and force zero.")]
    public void EnsureChain(string rootBoneName, int maxDepth = 0) => Invoke(SpringBoneSelector.ENSURE_CHAIN, maxDepth, text: [rootBoneName]);
    /// @brief 指定した根のチェーンがあるか。
    /// @param rootBoneName チェーンの根の骨の名前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool HasChain(string rootBoneName) => Invoke(SpringBoneSelector.HAS_CHAIN, text: [rootBoneName]).Flag;
    /// @brief 指定したチェーンが有効か。
    /// @param rootBoneName チェーンの根の骨の名前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query")]
    public bool IsChainEnabled(string rootBoneName) => Invoke(SpringBoneSelector.GET_CHAIN_ENABLED, text: [rootBoneName]).Flag;
    /// @brief 指定したチェーンの有効・無効を切り替える。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    /// @param enabled true で有効。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void SetChainEnabled(string rootBoneName, bool enabled) => Invoke(SpringBoneSelector.SET_CHAIN_ENABLED, enabled ? 1 : 0, text: [rootBoneName]);
    /// @brief チェーンの重み (0 〜 1) を返す。0 でアニメーションのまま、1 で完全に揺れる。
    /// @param rootBoneName チェーンの根の骨の名前。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "query", Units = "0_to_1")]
    public float GetWeight(string rootBoneName) => Invoke(SpringBoneSelector.GET_WEIGHT, text: [rootBoneName]).Scalar;
    /// @brief チェーンの重みを設定する。存在しないチェーンは変更しない。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    /// @param weight 重み。0 〜 1 に丸められる。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Missing named chains are unchanged; weight clamps to zero-to-one.")]
    public void SetWeight(string rootBoneName, float weight) => Invoke(SpringBoneSelector.SET_WEIGHT, values: [weight], text: [rootBoneName]);
    /// @brief チェーンの剛性と減衰を設定する。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    /// @param stiffness 剛性 (0 〜 1)。
    /// @param damping 減衰 (0 〜 1)。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "stiffness=0_to_1", "damping=0_to_1" })]
    public void SetSpring(string rootBoneName, float stiffness, float damping) => Invoke(SpringBoneSelector.SET_SPRING, values: [stiffness, damping], text: [rootBoneName]);
    /// @brief チェーンの曲がる角度の上限を設定する。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    /// @param degrees 角度の上限 [deg]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "degrees=degree" })]
    public void SetLimitAngle(string rootBoneName, float degrees) => Invoke(SpringBoneSelector.SET_LIMIT_ANGLE, values: [degrees], text: [rootBoneName]);
    /// @brief チェーンの衝突半径を設定する。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    /// @param radius 半径 [m]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "radius=m" })]
    public void SetRadius(string rootBoneName, float radius) => Invoke(SpringBoneSelector.SET_RADIUS, values: [radius], text: [rootBoneName]);
    /// @brief チェーンに加える外力 (風など) を設定する。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    /// @param direction 力の向き。ワールド座標。
    /// @param power 大きさ [m/s^2]。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "power=m/s^2" }, ParameterCoordinates = new[] { "direction=world" })]
    public void SetForce(string rootBoneName, Vector3 direction, float power) => Invoke(SpringBoneSelector.SET_FORCE, values: [direction.X, direction.Y, direction.Z, power], text: [rootBoneName]);
    /// @brief チェーンの外力を解除する。Play 中のみ。
    /// @param rootBoneName チェーンの根の骨の名前。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live")]
    public void ClearForce(string rootBoneName) => Invoke(SpringBoneSelector.CLEAR_FORCE, text: [rootBoneName]);
    /// @brief 慣性を捨てる。次の更新で静止状態からチェーンを組み直す。Play 中のみ。
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", Summary = "Drops inertia; the next native update rebuilds resting chain state.")]
    public void ResetAll() => Invoke(SpringBoneSelector.RESET_ALL);
}
