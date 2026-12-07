/// @file    Animator.cs
/// @brief   Animator サービスへ転送する型付き Component facade と、ブレンド重みの値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

public readonly struct BlendWeight
{
    public BlendWeight(string name, float weight) { Name = name; Weight = weight; }
    public string Name { get; }
    public float Weight { get; }
}

/// @note Play の同期 callback 内で既存 Animator サービスへ転送する。
public sealed class Animator : NativeComponent
{
    internal Animator(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.ANIMATOR, lifetimeToken) { }

    public void SetFloat(string name, float value) => Invoke(AnimatorSelector.SET_FLOAT, values: [value], text: [name]);
    [ApiContract(Call = "read")]
    public float GetFloat(string name) => Invoke(AnimatorSelector.GET_FLOAT, text: [name]).Scalar;
    public void SetInt(string name, int value) => Invoke(AnimatorSelector.SET_INT, integer: value, text: [name]);
    [ApiContract(Call = "read")]
    public int GetInt(string name) => Invoke(AnimatorSelector.GET_INT, text: [name]).Int32;
    public void SetBool(string name, bool value) => Invoke(AnimatorSelector.SET_BOOL, integer: value ? 1 : 0, text: [name]);
    [ApiContract(Call = "read")]
    public bool GetBool(string name) => Invoke(AnimatorSelector.GET_BOOL, text: [name]).Flag;
    public void SetTrigger(string name) => Invoke(AnimatorSelector.SET_TRIGGER, text: [name]);
    [ApiContract(Call = "read")]
    public bool IsInState(string name) => Invoke(AnimatorSelector.IS_IN_STATE, text: [name]).Flag;
    [ApiContract(Call = "read")]
    public float GetNormalizedTime() => Invoke(AnimatorSelector.GET_NORMALIZED_TIME).Scalar;
    [ApiContract(Call = "read")]
    public string GetCurrentState() => Invoke(AnimatorSelector.GET_CURRENT_STATE).String;
    [ApiContract(Call = "read")]
    public string GetBlendToState() => Invoke(AnimatorSelector.GET_BLEND_TO_STATE).String;
    [ApiContract(Call = "read")]
    public float GetBlendToNormalizedTime() => Invoke(AnimatorSelector.GET_BLEND_TO_NORMALIZED_TIME).Scalar;
    [ApiContract(Call = "read")]
    public float GetSpeed() => Invoke(AnimatorSelector.GET_SPEED).Scalar;
    [ApiContract(Call = "read")]
    public bool IsPlaying() => Invoke(AnimatorSelector.IS_PLAYING).Flag;
    [ApiContract(Call = "read")]
    public Vector3 GetRootMotionDeltaPosition() => Invoke(AnimatorSelector.GET_ROOT_MOTION_DELTA_POSITION).Vector3;
    [ApiContract(Call = "read")]
    public Quaternion GetRootMotionDeltaRotation() => Invoke(AnimatorSelector.GET_ROOT_MOTION_DELTA_ROTATION).Quaternion;
    [ApiContract(Call = "read")]
    public Vector3 GetRootMotionWorldDelta() => Invoke(AnimatorSelector.GET_ROOT_MOTION_WORLD_DELTA).Vector3;
    [ApiContract(Call = "read")]
    public Vector3 GetRootMotionWorldVelocity() => Invoke(AnimatorSelector.GET_ROOT_MOTION_WORLD_VELOCITY).Vector3;
    [ApiContract(Call = "read")]
    public float GetRootMotionDeltaTime() => Invoke(AnimatorSelector.GET_ROOT_MOTION_DELTA_TIME).Scalar;
    [ApiContract(Call = "read")]
    public bool IsRootMotionAppliedByEngine() => Invoke(AnimatorSelector.IS_ROOT_MOTION_APPLIED_BY_ENGINE).Flag;
    [ApiContract(Call = "read")]
    public int GetRootMotionMode() => Invoke(AnimatorSelector.GET_ROOT_MOTION_MODE).Int32;
    [ApiContract(Call = "read")]
    public float GetRootMotionPositionScale() => Invoke(AnimatorSelector.GET_ROOT_MOTION_POSITION_SCALE).Scalar;
    [ApiContract(Call = "read")]
    public float GetRootMotionRotationScale() => Invoke(AnimatorSelector.GET_ROOT_MOTION_ROTATION_SCALE).Scalar;
    [ApiContract(Call = "read")]
    public string GetRootMotionNodeName() => Invoke(AnimatorSelector.GET_ROOT_MOTION_NODE_NAME).String;
    public BlendWeight[] GetCurrentBlendWeights()
    {
        NativeServiceResult result = Invoke(AnimatorSelector.GET_CURRENT_BLEND_WEIGHTS);
        if (result.ValueCount != result.Text.Length) throw new InvalidOperationException("Invalid blend weights.");
        BlendWeight[] weights = new BlendWeight[result.ValueCount];
        for (int index = 0; index < weights.Length; index++) weights[index] = new(result.Text[index], result.Value(index));
        return weights;
    }
    /// @note 名前の文字列は返す値として確保する。集合の一時配列を作らず、呼出元の capacity を使う。
    /// @return 不足時は Required と Written=0、output は未変更。成功時は全件を既存の順序で書く。
    [ApiContract(Call = "read", Summary = "Copies every blend weight into caller storage. Transfer buffers are reused after pool warmup; returned nonempty names allocate owned strings. Insufficient capacity reports Required and Written=0 without changing output.", Failure = "insufficient_capacity_returns_required_and_written_zero_without_output_changes")]
    public CollectionReadResult GetCurrentBlendWeights(Span<BlendWeight> output)
    {
        ScriptExecutionScope scope = Scope();
        return scope.Bridge.ReadBlendWeights(scope, GameObject.ObjectId, output);
    }
    public void SetSpeed(float speed) => Invoke(AnimatorSelector.SET_SPEED, values: [speed]);
    public void SetLocalTimeScale(float scale) => Invoke(AnimatorSelector.SET_LOCAL_TIME_SCALE, values: [scale]);
    public void Play(string stateName) => Invoke(AnimatorSelector.PLAY, text: [stateName]);
    public void SetPlaying(bool playing) => Invoke(AnimatorSelector.SET_PLAYING, integer: playing ? 1 : 0);
    public void SetLayerWeight(string layerName, float weight) => Invoke(AnimatorSelector.SET_LAYER_WEIGHT, values: [weight], text: [layerName]);
    [ApiContract(Call = "read")]
    public float GetLayerWeight(string layerName) => Invoke(AnimatorSelector.GET_LAYER_WEIGHT, text: [layerName]).Scalar;
    [ApiContract(Call = "read")]
    public string GetLayerState(string layerName) => Invoke(AnimatorSelector.GET_LAYER_STATE, text: [layerName]).String;
    [ApiContract(Call = "read")]
    public bool IsLayerInState(string layerName, string stateName) => Invoke(AnimatorSelector.IS_LAYER_IN_STATE, text: [layerName, stateName]).Flag;
    public void PlayLayerState(string layerName, string stateName) => Invoke(AnimatorSelector.PLAY_LAYER_STATE, text: [layerName, stateName]);
    public void SetLayerMask(string layerName, string maskPath) => Invoke(AnimatorSelector.SET_LAYER_MASK, text: [layerName, maskPath]);
    [ApiContract(Call = "read")]
    public string GetLayerMask(string layerName) => Invoke(AnimatorSelector.GET_LAYER_MASK, text: [layerName]).String;
    public void PlaySlot(string layerName, string sourcePath, string clipName, float fadeIn = 0.15f, float fadeOut = 0.15f, float speed = 1f, bool loop = false) => Invoke(AnimatorSelector.PLAY_SLOT, integer: loop ? 1 : 0, values: [fadeIn, fadeOut, speed], text: [layerName, sourcePath, clipName]);
    public void StopSlot(string layerName, float fadeOut = -1f) => Invoke(AnimatorSelector.STOP_SLOT, values: [fadeOut], text: [layerName]);
    [ApiContract(Call = "read")]
    public bool IsSlotPlaying(string layerName) => Invoke(AnimatorSelector.IS_SLOT_PLAYING, text: [layerName]).Flag;
    [ApiContract(Call = "read")]
    public float GetSlotWeight(string layerName) => Invoke(AnimatorSelector.GET_SLOT_WEIGHT, text: [layerName]).Scalar;
    public void SetSlotSpeed(string layerName, float speed) => Invoke(AnimatorSelector.SET_SLOT_SPEED, values: [speed], text: [layerName]);
    [ApiContract(Call = "read")]
    public float GetSlotTime(string layerName) => Invoke(AnimatorSelector.GET_SLOT_TIME, text: [layerName]).Scalar;
    public void SetStateSpeed(string stateName, float speed) => Invoke(AnimatorSelector.SET_STATE_SPEED, values: [speed], text: [stateName]);
    [ApiContract(Call = "read")]
    public float GetStateSpeed(string stateName) => Invoke(AnimatorSelector.GET_STATE_SPEED, text: [stateName]).Scalar;
    public void SetMorphWeight(string morphName, float weight) => Invoke(AnimatorSelector.SET_MORPH_WEIGHT, values: [weight], text: [morphName]);
    [ApiContract(Call = "read")]
    public float GetMorphWeight(string morphName) => Invoke(AnimatorSelector.GET_MORPH_WEIGHT, text: [morphName]).Scalar;
    public void SetRootMotionMode(int mode) => Invoke(AnimatorSelector.SET_ROOT_MOTION_MODE, integer: mode);
    public void SetRootMotionPositionScale(float scale) => Invoke(AnimatorSelector.SET_ROOT_MOTION_POSITION_SCALE, values: [scale]);
    public void SetRootMotionRotationScale(float scale) => Invoke(AnimatorSelector.SET_ROOT_MOTION_ROTATION_SCALE, values: [scale]);
    public void SetRootMotionNodeName(string nodeName) => Invoke(AnimatorSelector.SET_ROOT_MOTION_NODE_NAME, text: [nodeName]);
    /// @note 遠くの骨格は姿勢を計算する間隔だけを延ばす。再生時刻とイベントは毎フレーム進め、IK などが姿勢を使う場合は毎フレーム計算する。
    [ApiContract(Summary = "Configure pose update LOD using nearest enabled scene camera. Distances are world metres and intervals are seconds. Near poses evaluate every frame; defaults are disabled. Clocks/events continue each frame; root motion, external poses, layers, IK and spring bones use full-rate fallback.", Failure = "invalid_or_nonfinite_arguments_leave_settings_unchanged")]
    public void SetUpdateLod(bool enabled, float nearDistance = 20f, float farDistance = 60f, float midInterval = 1f / 30f, float farInterval = 1f / 15f)
        => Invoke(AnimatorSelector.SET_UPDATE_LOD, integer: enabled ? 1 : 0, values: [nearDistance, farDistance, midInterval, farInterval]);
}
