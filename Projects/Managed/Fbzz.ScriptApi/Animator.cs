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

/// @brief 現在のブレンドに使われているクリップ 1 つ分の名前と重み。
public readonly struct BlendWeight
{
    /// @brief BlendWeight を作る。
    /// @param name クリップ (またはブレンドの要素) の名前。
    /// @param weight 重み。
    public BlendWeight(string name, float weight) { Name = name; Weight = weight; }
    /// @brief クリップ (またはブレンドの要素) の名前。
    public string Name { get; }
    /// @brief ブレンドでの重み。
    public float Weight { get; }
}

/// @brief アニメーションの再生・パラメーター・レイヤー・ルートモーションを操作する Animator の型付き facade。
/// @note Play の同期 callback 内で既存 Animator サービスへ転送する。
public sealed class Animator : NativeComponent
{
    internal Animator(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.ANIMATOR, lifetimeToken) { }

    /// @brief float パラメーターを設定する。
    /// @param name パラメーター名。
    /// @param value 設定する値。
    public void SetFloat(string name, float value) => Invoke(AnimatorSelector.SET_FLOAT, values: [value], text: [name]);
    /// @brief float パラメーターを返す。
    /// @param name パラメーター名。
    /// @return 現在の値。パラメーターが無ければ 0。
    [ApiContract(Call = "read")]
    public float GetFloat(string name) => Invoke(AnimatorSelector.GET_FLOAT, text: [name]).Scalar;
    /// @brief int パラメーターを設定する。
    /// @param name パラメーター名。
    /// @param value 設定する値。
    public void SetInt(string name, int value) => Invoke(AnimatorSelector.SET_INT, integer: value, text: [name]);
    /// @brief int パラメーターを返す。
    /// @param name パラメーター名。
    /// @return 現在の値。パラメーターが無ければ 0。
    [ApiContract(Call = "read")]
    public int GetInt(string name) => Invoke(AnimatorSelector.GET_INT, text: [name]).Int32;
    /// @brief bool パラメーターを設定する。
    /// @param name パラメーター名。
    /// @param value 設定する値。
    public void SetBool(string name, bool value) => Invoke(AnimatorSelector.SET_BOOL, integer: value ? 1 : 0, text: [name]);
    /// @brief bool パラメーターを返す。
    /// @param name パラメーター名。
    /// @return 現在の値。パラメーターが無ければ false。
    [ApiContract(Call = "read")]
    public bool GetBool(string name) => Invoke(AnimatorSelector.GET_BOOL, text: [name]).Flag;
    /// @brief トリガーを発火する。
    /// @param name トリガー名。
    public void SetTrigger(string name) => Invoke(AnimatorSelector.SET_TRIGGER, text: [name]);
    /// @brief 現在のステートが指定のステートか。
    /// @param name ステート名。
    [ApiContract(Call = "read")]
    public bool IsInState(string name) => Invoke(AnimatorSelector.IS_IN_STATE, text: [name]).Flag;
    /// @brief 現在のステートの正規化した再生時間を返す。無ければ 0。
    [ApiContract(Call = "read")]
    public float GetNormalizedTime() => Invoke(AnimatorSelector.GET_NORMALIZED_TIME).Scalar;
    /// @brief 現在のステート名を返す。
    [ApiContract(Call = "read")]
    public string GetCurrentState() => Invoke(AnimatorSelector.GET_CURRENT_STATE).String;
    /// @brief クロスフェード先のステート名を返す。遷移中でなければ空文字。
    [ApiContract(Call = "read")]
    public string GetBlendToState() => Invoke(AnimatorSelector.GET_BLEND_TO_STATE).String;
    /// @brief クロスフェード先のステートの正規化した再生時間を返す。
    [ApiContract(Call = "read")]
    public float GetBlendToNormalizedTime() => Invoke(AnimatorSelector.GET_BLEND_TO_NORMALIZED_TIME).Scalar;
    /// @brief Animator 全体の再生速度の倍率を返す。
    [ApiContract(Call = "read")]
    public float GetSpeed() => Invoke(AnimatorSelector.GET_SPEED).Scalar;
    /// @brief Animator の時間が進んでいるか。SetPlaying(false) で止めている間は false。
    [ApiContract(Call = "read")]
    public bool IsPlaying() => Invoke(AnimatorSelector.IS_PLAYING).Flag;
    /// @brief 直近のルートモーションの移動量 (ローカル空間) [m] を返す。エンジンが適用した結果を後から読む用途で、Update から呼ぶと 1 フレーム前の値になる。
    [ApiContract(Call = "read")]
    public Vector3 GetRootMotionDeltaPosition() => Invoke(AnimatorSelector.GET_ROOT_MOTION_DELTA_POSITION).Vector3;
    /// @brief 直近のルートモーションの回転量 (ローカル空間) を返す。Update から呼ぶと 1 フレーム前の値になる。
    [ApiContract(Call = "read")]
    public Quaternion GetRootMotionDeltaRotation() => Invoke(AnimatorSelector.GET_ROOT_MOTION_DELTA_ROTATION).Quaternion;
    /// @brief 直近のルートモーションの移動量 (ワールド空間) [m] を返す。Update から呼ぶと 1 フレーム前の値になる。
    [ApiContract(Call = "read")]
    public Vector3 GetRootMotionWorldDelta() => Invoke(AnimatorSelector.GET_ROOT_MOTION_WORLD_DELTA).Vector3;
    /// @brief ルートモーションのワールド空間の速度 [m/s] を返す。Update から呼ぶと 1 フレーム前の値になる。
    [ApiContract(Call = "read")]
    public Vector3 GetRootMotionWorldVelocity() => Invoke(AnimatorSelector.GET_ROOT_MOTION_WORLD_VELOCITY).Vector3;
    /// @brief ルートモーションを抽出した時間幅 [s] を返す。
    [ApiContract(Call = "read")]
    public float GetRootMotionDeltaTime() => Invoke(AnimatorSelector.GET_ROOT_MOTION_DELTA_TIME).Scalar;
    /// @brief ルートモーションをエンジンが Transform / 剛体へ適用済みか。抽出のみのモードでは false。
    [ApiContract(Call = "read")]
    public bool IsRootMotionAppliedByEngine() => Invoke(AnimatorSelector.IS_ROOT_MOTION_APPLIED_BY_ENGINE).Flag;
    /// @brief ルートモーションの受け取り方を返す。値は SetRootMotionMode と同じ (0 無効、1 Transform へ適用、2 抽出のみ、3 剛体へ適用)。
    [ApiContract(Call = "read")]
    public int GetRootMotionMode() => Invoke(AnimatorSelector.GET_ROOT_MOTION_MODE).Int32;
    /// @brief ルートモーションの位置に掛ける倍率を返す。
    [ApiContract(Call = "read")]
    public float GetRootMotionPositionScale() => Invoke(AnimatorSelector.GET_ROOT_MOTION_POSITION_SCALE).Scalar;
    /// @brief ルートモーションの回転に掛ける倍率を返す。
    [ApiContract(Call = "read")]
    public float GetRootMotionRotationScale() => Invoke(AnimatorSelector.GET_ROOT_MOTION_ROTATION_SCALE).Scalar;
    /// @brief ルートモーションに使うノード名を返す。空文字ならクリップ指定のトラックを使っている。
    [ApiContract(Call = "read")]
    public string GetRootMotionNodeName() => Invoke(AnimatorSelector.GET_ROOT_MOTION_NODE_NAME).String;
    /// @brief 現在のブレンドの重みを新しい配列で返す。
    public BlendWeight[] GetCurrentBlendWeights()
    {
        NativeServiceResult result = Invoke(AnimatorSelector.GET_CURRENT_BLEND_WEIGHTS);
        if (result.ValueCount != result.Text.Length) throw new InvalidOperationException("Invalid blend weights.");
        BlendWeight[] weights = new BlendWeight[result.ValueCount];
        for (int index = 0; index < weights.Length; index++) weights[index] = new(result.Text[index], result.Value(index));
        return weights;
    }
    /// @brief 現在のブレンドの重みを呼び出し側のバッファへ書き出す。
    /// @param output 出力先。全件が入る長さが必要。
    /// @note 名前の文字列は返す値として確保する。集合の一時配列を作らず、呼出元の capacity を使う。
    /// @return 不足時は Required と Written=0、output は未変更。成功時は全件を既存の順序で書く。
    [ApiContract(Call = "read", Summary = "Copies every blend weight into caller storage. Transfer buffers are reused after pool warmup; returned nonempty names allocate owned strings. Insufficient capacity reports Required and Written=0 without changing output.", Failure = "insufficient_capacity_returns_required_and_written_zero_without_output_changes")]
    public CollectionReadResult GetCurrentBlendWeights(Span<BlendWeight> output)
    {
        ScriptExecutionScope scope = Scope();
        return scope.Bridge.ReadBlendWeights(scope, GameObject.ObjectId, output);
    }
    /// @brief Animator 全体 (スロットを含む) の再生速度の倍率を設定する。
    /// @param speed 再生速度の倍率。
    public void SetSpeed(float speed) => Invoke(AnimatorSelector.SET_SPEED, values: [speed]);
    /// @brief Animator の時計の倍率を設定する。SetSpeed の凍結用の速度とは独立している。
    /// @param scale 時計の倍率。0 から 8 で、1 が通常。
    public void SetLocalTimeScale(float scale) => Invoke(AnimatorSelector.SET_LOCAL_TIME_SCALE, values: [scale]);
    /// @brief 指定のステートへ即座に切り替え、先頭から再生する。
    /// @param stateName 再生するステート名。
    public void Play(string stateName) => Invoke(AnimatorSelector.PLAY, text: [stateName]);
    /// @brief 時間の進行そのものを止める・再開する。SetSpeed(0) と違い、再開時に速度を覚えておく必要がない。
    /// @param playing false で時間を止める。
    public void SetPlaying(bool playing) => Invoke(AnimatorSelector.SET_PLAYING, integer: playing ? 1 : 0);
    /// @brief レイヤーの重みを設定する。
    /// @param layerName レイヤー名。
    /// @param weight 重み。
    public void SetLayerWeight(string layerName, float weight) => Invoke(AnimatorSelector.SET_LAYER_WEIGHT, values: [weight], text: [layerName]);
    /// @brief レイヤーの重みを返す。
    /// @param layerName レイヤー名。
    [ApiContract(Call = "read")]
    public float GetLayerWeight(string layerName) => Invoke(AnimatorSelector.GET_LAYER_WEIGHT, text: [layerName]).Scalar;
    /// @brief レイヤーの現在のステート名を返す。独自のステートマシンを持たないレイヤーは stateName を返す。
    /// @param layerName レイヤー名。
    [ApiContract(Call = "read")]
    public string GetLayerState(string layerName) => Invoke(AnimatorSelector.GET_LAYER_STATE, text: [layerName]).String;
    /// @brief レイヤーが指定のステートにいるか。
    /// @param layerName レイヤー名。
    /// @param stateName ステート名。
    [ApiContract(Call = "read")]
    public bool IsLayerInState(string layerName, string stateName) => Invoke(AnimatorSelector.IS_LAYER_IN_STATE, text: [layerName, stateName]).Flag;
    /// @brief レイヤーのステートマシンを指定のステートへ、クロスフェードなしで即座に飛ばす。
    /// @param layerName レイヤー名。
    /// @param stateName ステート名。
    public void PlayLayerState(string layerName, string stateName) => Invoke(AnimatorSelector.PLAY_LAYER_STATE, text: [layerName, stateName]);
    /// @brief レイヤーのマスク (.mask アセット) を差し替える。空文字でマスクを解除する。
    /// @param layerName レイヤー名。
    /// @param maskPath .mask アセットのパス。
    public void SetLayerMask(string layerName, string maskPath) => Invoke(AnimatorSelector.SET_LAYER_MASK, text: [layerName, maskPath]);
    /// @brief レイヤーに設定されたマスクのパスを返す。
    /// @param layerName レイヤー名。
    [ApiContract(Call = "read")]
    public string GetLayerMask(string layerName) => Invoke(AnimatorSelector.GET_LAYER_MASK, text: [layerName]).String;
    /// @brief 指定のレイヤーへクリップを割り込ませて再生する。終端で自動的にフェードアウトする。
    /// @param layerName レイヤー名。
    /// @param sourcePath クリップを含むソースのパス。
    /// @param clipName クリップ名。
    /// @param fadeIn フェードインの時間 [s]。
    /// @param fadeOut フェードアウトの時間 [s]。
    /// @param speed 再生速度の倍率。
    /// @param loop true ならループ再生する。
    public void PlaySlot(string layerName, string sourcePath, string clipName, float fadeIn = 0.15f, float fadeOut = 0.15f, float speed = 1f, bool loop = false) => Invoke(AnimatorSelector.PLAY_SLOT, integer: loop ? 1 : 0, values: [fadeIn, fadeOut, speed], text: [layerName, sourcePath, clipName]);
    /// @brief レイヤーのスロット再生を止める。
    /// @param layerName レイヤー名。
    /// @param fadeOut フェードアウトの時間 [s]。負なら PlaySlot で指定した値を使う。
    public void StopSlot(string layerName, float fadeOut = -1f) => Invoke(AnimatorSelector.STOP_SLOT, values: [fadeOut], text: [layerName]);
    /// @brief レイヤーでスロットが再生中か。
    /// @param layerName レイヤー名。
    [ApiContract(Call = "read")]
    public bool IsSlotPlaying(string layerName) => Invoke(AnimatorSelector.IS_SLOT_PLAYING, text: [layerName]).Flag;
    /// @brief レイヤーのスロットの現在の重みを返す。
    /// @param layerName レイヤー名。
    [ApiContract(Call = "read")]
    public float GetSlotWeight(string layerName) => Invoke(AnimatorSelector.GET_SLOT_WEIGHT, text: [layerName]).Scalar;
    /// @brief 再生中のスロットの速度を途中で書き換える (PlaySlot の speed を上書きする)。再生していなければ何もしない。
    /// @param layerName レイヤー名。
    /// @param speed 再生速度の倍率。
    public void SetSlotSpeed(string layerName, float speed) => Invoke(AnimatorSelector.SET_SLOT_SPEED, values: [speed], text: [layerName]);
    /// @brief スロットのクリップ内の再生時間 [s] を返す。再生していなければ 0。
    /// @param layerName レイヤー名。
    [ApiContract(Call = "read")]
    public float GetSlotTime(string layerName) => Invoke(AnimatorSelector.GET_SLOT_TIME, text: [layerName]).Scalar;
    /// @brief Base Layer の指定のステートだけの再生速度を実行時に書き換える (.animcontroller の speed を上書きする)。コントローラーを読み直すと既定値へ戻る。
    /// @param stateName ステート名。
    /// @param speed 再生速度の倍率。
    public void SetStateSpeed(string stateName, float speed) => Invoke(AnimatorSelector.SET_STATE_SPEED, values: [speed], text: [stateName]);
    /// @brief Base Layer の指定のステートの再生速度を返す。
    /// @param stateName ステート名。
    /// @return 速度の倍率。見つからなければ 1。
    [ApiContract(Call = "read")]
    public float GetStateSpeed(string stateName) => Invoke(AnimatorSelector.GET_STATE_SPEED, text: [stateName]).Scalar;
    /// @brief モーフの重みを設定する。
    /// @param morphName モーフ名。
    /// @param weight 重み。
    public void SetMorphWeight(string morphName, float weight) => Invoke(AnimatorSelector.SET_MORPH_WEIGHT, values: [weight], text: [morphName]);
    /// @brief モーフの重みを返す。
    /// @param morphName モーフ名。
    /// @return 重み。モーフが無ければ 0。
    [ApiContract(Call = "read")]
    public float GetMorphWeight(string morphName) => Invoke(AnimatorSelector.GET_MORPH_WEIGHT, text: [morphName]).Scalar;
    /// @brief ルートモーションの受け取り方を実行時に切り替える。
    /// @param mode 0 は無効、1 は Transform へ適用、2 は抽出のみ、3 は剛体へ適用。
    public void SetRootMotionMode(int mode) => Invoke(AnimatorSelector.SET_ROOT_MOTION_MODE, integer: mode);
    /// @brief 抽出したルートモーションの位置に掛ける倍率を設定する。アニメーションの歩幅とゲームの速度を合わせる用途。
    /// @param scale 倍率。
    public void SetRootMotionPositionScale(float scale) => Invoke(AnimatorSelector.SET_ROOT_MOTION_POSITION_SCALE, values: [scale]);
    /// @brief 抽出したルートモーションの回転に掛ける倍率を設定する。
    /// @param scale 倍率。
    public void SetRootMotionRotationScale(float scale) => Invoke(AnimatorSelector.SET_ROOT_MOTION_ROTATION_SCALE, values: [scale]);
    /// @brief 名前でルートモーションのトラックを差し替える。空文字でクリップ指定へ戻す。
    /// @param nodeName ノード名。
    public void SetRootMotionNodeName(string nodeName) => Invoke(AnimatorSelector.SET_ROOT_MOTION_NODE_NAME, text: [nodeName]);
    /// @brief 遠くのキャラクターの姿勢計算の間隔を延ばす LOD を設定する。距離は最も近い有効なシーンカメラからのワールド距離。近距離は毎フレーム評価し、再生時刻とイベントは毎フレーム進む。ルートモーション・外部の姿勢・レイヤー・IK・スプリングボーンを使うときは毎フレーム計算する。非有限値などの不正な引数は設定を変えない。
    /// @param enabled true で LOD を有効にする。既定は無効。
    /// @param nearDistance この距離 [m] 以内は毎フレーム評価する。
    /// @param farDistance この距離 [m] 以上は farInterval で評価する。
    /// @param midInterval 近距離と遠距離の間の評価間隔 [s]。
    /// @param farInterval 遠距離の評価間隔 [s]。
    /// @note 遠くの骨格は姿勢を計算する間隔だけを延ばす。再生時刻とイベントは毎フレーム進め、IK などが姿勢を使う場合は毎フレーム計算する。
    [ApiContract(Summary = "Configure pose update LOD using nearest enabled scene camera. Distances are world metres and intervals are seconds. Near poses evaluate every frame; defaults are disabled. Clocks/events continue each frame; root motion, external poses, layers, IK and spring bones use full-rate fallback.", Failure = "invalid_or_nonfinite_arguments_leave_settings_unchanged")]
    public void SetUpdateLod(bool enabled, float nearDistance = 20f, float farDistance = 60f, float midInterval = 1f / 30f, float farInterval = 1f / 15f)
        => Invoke(AnimatorSelector.SET_UPDATE_LOD, integer: enabled ? 1 : 0, values: [nearDistance, farDistance, midInterval, farInterval]);
}
