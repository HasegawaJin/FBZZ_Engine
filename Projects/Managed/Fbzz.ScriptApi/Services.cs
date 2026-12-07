/// @file    Services.cs
/// @brief   既存 native Component の寿命を照合する型付きゲーム用サービス。
/// @author  Hasegawa Jin
/// @date    2026-10-04
using System;

namespace Fbzz;

/// @note 設定保存にも対応する値型。座標系と単位は各サービスの契約に従う。
public readonly struct Vector2
{
    public Vector2(float x, float y) { X = x; Y = y; }
    public float X { get; }
    public float Y { get; }
    public static Vector2 ZERO => new(0f, 0f);
}

/// @note 色では W が alpha。HDR RGB を丸めない。
public readonly struct Vector4
{
    public Vector4(float x, float y, float z, float w) { X = x; Y = y; Z = z; W = w; }
    public float X { get; }
    public float Y { get; }
    public float Z { get; }
    public float W { get; }
}

/// @note Host bridge 用の値応答。Engine の所有 pointer を含めない。
public readonly struct NativeServiceResult
{
    public NativeServiceResult(float[] values, string[] text, long integer, GameObject? gameObject)
        : this(values.AsSpan(), text, integer, gameObject) { }
    /// @note 小さい値応答は inline に所有し、借用 packet や pool の記憶域を保持しない。
    internal NativeServiceResult(ReadOnlySpan<float> values, string[] text, long integer, GameObject? gameObject, float[]? ownedValues = null)
    {
        ValueCount = values.Length;
        m_values = values.Length > 8 ? ownedValues ?? values.ToArray() : null;
        m_0 = values.Length > 0 ? values[0] : 0f; m_1 = values.Length > 1 ? values[1] : 0f;
        m_2 = values.Length > 2 ? values[2] : 0f; m_3 = values.Length > 3 ? values[3] : 0f;
        m_4 = values.Length > 4 ? values[4] : 0f; m_5 = values.Length > 5 ? values[5] : 0f;
        m_6 = values.Length > 6 ? values[6] : 0f; m_7 = values.Length > 7 ? values[7] : 0f;
        Text = text; Integer = integer; GameObject = gameObject;
    }
    /// @note 9 個以上の数値を返す場合の所有配列。呼び出しに使った一時バッファには依存しない。
    readonly float[]? m_values;
    /// @note 8 個までの戻り値はこの構造体に直接保持し、短いベクトルなどの取得ごとに配列を確保せずに済ませる。
    readonly float m_0, m_1, m_2, m_3, m_4, m_5, m_6, m_7;
    /// @return 呼出元が保持できる通常配列。小さい inline 応答は、この明示的な配列投影時にだけ確保する。
    public float[] Values
    {
        get
        {
            if (m_values is not null) return m_values;
            if (ValueCount == 0) return [];
            float[] result = new float[ValueCount];
            for (int index = 0; index < result.Length; index++) result[index] = Value(index);
            return result;
        }
    }
    internal int ValueCount { get; }
    internal float Value(int index)
    {
        if ((uint)index >= (uint)ValueCount) throw new ArgumentOutOfRangeException(nameof(index));
        if (m_values is not null) return m_values[index];
        return index switch { 0 => m_0, 1 => m_1, 2 => m_2, 3 => m_3, 4 => m_4, 5 => m_5, 6 => m_6, _ => m_7 };
    }
    public string[] Text { get; }
    public long Integer { get; }
    public GameObject? GameObject { get; }
    internal float Scalar => ValueCount == 1 ? Value(0) : throw new InvalidOperationException("Invalid native scalar response.");
    internal bool Flag => Integer switch { 0 => false, 1 => true, _ => throw new InvalidOperationException("Invalid native flag response.") };
    internal int Int32 => checked((int)Integer);
    internal string String => Text.Length == 1 ? Text[0] : throw new InvalidOperationException("Invalid native string response.");
    internal Vector2 Vector2 => ValueCount == 2 ? new(Value(0), Value(1)) : throw new InvalidOperationException("Invalid native Vector2 response.");
    internal Vector3 Vector3 => ValueCount == 3 ? new(Value(0), Value(1), Value(2)) : throw new InvalidOperationException("Invalid native Vector3 response.");
    internal Vector4 Vector4 => ValueCount == 4 ? new(Value(0), Value(1), Value(2), Value(3)) : throw new InvalidOperationException("Invalid native Vector4 response.");
    internal Quaternion Quaternion => ValueCount == 4 ? new(Value(0), Value(1), Value(2), Value(3)) : throw new InvalidOperationException("Invalid native Quaternion response.");
}

/// @note 取得時の Component birth token を保持する。除去・再追加で復活せず、明示的な GetComponent が新しい参照を返す。
public abstract class NativeComponent : Component, IEquatable<NativeComponent>
{
    internal NativeComponent(GameObject owner, uint kind, ulong lifetimeToken = 0)
    { m_owner = owner; m_kind = kind; LifetimeToken = lifetimeToken != 0 ? lifetimeToken : NativeComponentFactory.CaptureLifetime(owner, kind); }
    /// @note 取得した時点のコンポーネントの寿命を識別する。同じ個体に同じ型を付け直しても古い参照は失効する。
    internal ulong LifetimeToken { get; }
    readonly GameObject m_owner;
    readonly uint m_kind;
    /// @note 純粋な取得時 identity 比較。失効で null 扱いにせず、Engine scope を要求しない。
    public bool Equals(NativeComponent? other) => other is not null && m_kind == other.m_kind
        && LifetimeToken == other.LifetimeToken && m_owner.Equals(other.m_owner);
    public override bool Equals(object? other) => other is NativeComponent component && Equals(component);
    public override int GetHashCode() => HashCode.Combine(m_owner, m_kind, LifetimeToken);
    public override GameObject GameObject => m_owner;
    public override bool IsAlive
    {
        get
        {
            ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
            return m_owner.SceneLifetime == scope.SceneLifetime && LifetimeToken != 0
                && scope.Bridge.ReadComponentLifetime(scope, m_owner.ObjectId, m_kind) == LifetimeToken;
        }
    }
    private protected ScriptExecutionScope Scope()
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (m_owner.SceneLifetime != scope.SceneLifetime) throw new InvalidOperationException("The Component belongs to another scene.");
        if (LifetimeToken == 0 || scope.Bridge.ReadComponentLifetime(scope, m_owner.ObjectId, m_kind) != LifetimeToken)
            throw new InvalidOperationException("The Component lifetime has expired; obtain a new Component reference explicitly.");
        return scope;
    }
    private protected UI WidgetUI() { Scope(); return m_owner.UI; }
    protected NativeServiceResult Invoke(uint service, uint method, bool readOnly, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default, GameObject? related = null)
    {
        ScriptExecutionScope scope = Scope();
        foreach (float value in values) if (!float.IsFinite(value)) throw new ArgumentOutOfRangeException(nameof(values));
        foreach (string value in text) ArgumentNullException.ThrowIfNull(value);
        if (related is not null && (related.SceneLifetime != scope.SceneLifetime || related.ObjectId == 0))
            throw new InvalidOperationException("The related reference is unresolved or belongs to another scene.");
        return scope.Bridge.InvokeService(scope, m_owner.ObjectId, service, method, integer, values, text, related, readOnly);
    }
    /// @brief 契約 (ManagedServiceSelectors.inl) が宣言する selector を名前で呼ぶ。
    /// @note サービス番号・素の selector 番号・読み取りかは selector の型と値から決まり、呼び出し側が数値や true / false を渡さない。
    protected NativeServiceResult Invoke<TSelector>(TSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default, GameObject? related = null) where TSelector : unmanaged, Enum
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return Invoke(service, number, read, integer, values, text, related);
    }
    /// @brief 取得済みの scope で selector を呼ぶ。1 回の同期操作の中で寿命検査を繰り返さない転送パケット用。
    private protected NativeServiceResult InvokeInScope<TSelector>(ScriptExecutionScope scope, TSelector selector, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text) where TSelector : unmanaged, Enum
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return scope.Bridge.InvokeService(scope, m_owner.ObjectId, service, number, integer, values, text, null, read);
    }
}

public enum CameraClearMode { SOLID_COLOR = 0, DEPTH_ONLY = 1 }
public readonly struct Ray
{
    public Ray(Vector3 origin, Vector3 direction) { Origin = origin; Direction = direction; }
    public Vector3 Origin { get; }
    public Vector3 Direction { get; }
    internal static Ray From(NativeServiceResult result)
    {
        if (result.ValueCount != 6) throw new InvalidOperationException("Invalid native Ray response.");
        return new(new(result.Value(0), result.Value(1), result.Value(2)), new(result.Value(3), result.Value(4), result.Value(5)));
    }
}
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

/// @note Play の同期 callback 内で既存 AudioSource サービスへ転送する。
public sealed partial class AudioSource : NativeComponent
{
    internal AudioSource(GameObject owner, ulong lifetimeToken = 0) : base(owner, 6, lifetimeToken) { }
    public void Play() => Invoke(AudioSelector.PLAY);
    public void Stop() => Invoke(AudioSelector.STOP);
    public void Pause() => Invoke(AudioSelector.PAUSE);
    public void Resume() => Invoke(AudioSelector.RESUME);
    [ApiContract(Call = "read")]
    public bool IsPlaying() => Invoke(AudioSelector.IS_PLAYING).Flag;
    [ApiContract(Call = "read")]
    public float GetVolume() => Invoke(AudioSelector.GET_VOLUME).Scalar;
    [ApiContract(Call = "read")]
    public float GetPitch() => Invoke(AudioSelector.GET_PITCH).Scalar;
    [ApiContract(Call = "read")]
    public bool GetLoop() => Invoke(AudioSelector.GET_LOOP).Flag;
    [ApiContract(Call = "read")]
    public bool IsPaused() => Invoke(AudioSelector.IS_PAUSED).Flag;
    [ApiContract(Call = "read")]
    public float GetSpatialBlend() => Invoke(AudioSelector.GET_SPATIAL_BLEND).Scalar;
    [ApiContract(Call = "read")]
    public string GetBus() => Invoke(AudioSelector.GET_BUS).String;
    public void Play(string clipPath) => Invoke(AudioSelector.PLAY_PATH, text: [clipPath]);
    public void SetVolume(float volume) => Invoke(AudioSelector.SET_VOLUME, values: [volume]);
    public void SetLoop(bool loop) => Invoke(AudioSelector.SET_LOOP, loop ? 1 : 0);
    public void SetPitch(float pitch) => Invoke(AudioSelector.SET_PITCH, values: [pitch]);
    public void SetSpatialBlend(float blend) => Invoke(AudioSelector.SET_SPATIAL_BLEND, values: [blend]);
    public void Set3DDistances(float minDistance, float maxDistance, float rolloff = 1f) => Invoke(AudioSelector.SET_3D_DISTANCES, values: [minDistance, maxDistance, rolloff]);
    public void PlayOneShot(string clipPath, float volumeScale = 1f) => Invoke(AudioSelector.PLAY_ONE_SHOT, values: [volumeScale], text: [clipPath]);
    public void FadeTo(float gain, float seconds) => Invoke(AudioSelector.FADE_TO, values: [gain, seconds]);
    public void FadeOutAndStop(float seconds) => Invoke(AudioSelector.FADE_OUT_AND_STOP, values: [seconds]);
    public void SetBus(string bus) => Invoke(AudioSelector.SET_BUS, text: [bus]);
    public void PlayClip(SynthClip clip) => Invoke(AudioSelector.PLAY_CLIP, clip.Handle);
    public void PlayClipAsSource(SynthClip clip) => Invoke(AudioSelector.PLAY_CLIP_AS_SOURCE, clip.Handle);
    public void PlaySynth(SynthSpec spec) => Invoke(AudioSelector.PLAY_SYNTH_SPEC, spec.Packed, values: spec.Values);
    public void PlaySynth(SynthPreset preset, uint seed = 0)
    { ScriptAudio.CheckPreset(preset); Invoke(AudioSelector.PLAY_SYNTH_PRESET, ScriptAudio.Pack(preset, seed)); }
}

/// @note 2D 音・合成音資源・所有 loop を扱う GameObject サービス。主 AudioSource Component を要求しない。
public sealed class ScriptAudio
{
    internal ScriptAudio(GameObject owner) { m_owner = owner; }
    readonly GameObject m_owner;
    NativeServiceResult Invoke(AudioSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
        => OwnerServiceCall.Invoke(m_owner, selector, integer, values, text);
    [ApiContract(Call = "read")]
    public bool IsBGMPlaying() => Invoke(AudioSelector.IS_BGM_PLAYING).Flag;
    public bool Preload(string clipPath) => Invoke(AudioSelector.PRELOAD, text: [clipPath]).Flag;
    public void PlayAtPoint(string clipPath, Vector3 position, float volume = 1f) => Invoke(AudioSelector.PLAY_AT_POINT, values: [position.X, position.Y, position.Z, volume], text: [clipPath]);
    public void PlayBGM(string clipPath, bool loop = true, float fadeSeconds = 0f) => Invoke(AudioSelector.PLAY_BGM, loop ? 1 : 0, values: [fadeSeconds], text: [clipPath]);
    public void StopBGM(float fadeSeconds = 0f) => Invoke(AudioSelector.STOP_BGM, values: [fadeSeconds]);
    public void SetBusVolume(string bus, float volume) => Invoke(AudioSelector.SET_BUS_VOLUME, values: [volume], text: [bus]);
    [ApiContract(Call = "read")]
    public float GetBusVolume(string bus) => Invoke(AudioSelector.GET_BUS_VOLUME, text: [bus]).Scalar;
    public void SetBusLowPass(string bus, float normalizedCutoff) => Invoke(AudioSelector.SET_BUS_LOW_PASS, values: [normalizedCutoff], text: [bus]);
    public SynthSpec MakeSpec(SynthPreset preset, uint seed = 0)
    { CheckPreset(preset); return SynthSpec.From(Invoke(AudioSelector.MAKE_SPEC, Pack(preset, seed))); }
    public SynthSpec MutateSpec(SynthSpec spec, float amount, uint seed)
    {
        if (!float.IsFinite(amount) || amount < 0f || amount > 1f) throw new ArgumentOutOfRangeException(nameof(amount));
        float[] values = new float[20]; spec.Values.CopyTo(values, 0); values[19] = amount;
        return SynthSpec.From(Invoke(AudioSelector.MUTATE_SPEC, spec.Packed, values: values, text: [seed.ToString(System.Globalization.CultureInfo.InvariantCulture)]));
    }
    public bool LoadSpec(string path, out SynthSpec spec)
    {
        NativeServiceResult result = Invoke(AudioSelector.LOAD_SPEC, text: [path]);
        if (result.ValueCount == 0) { spec = default; return false; }
        spec = SynthSpec.From(result); return true;
    }
    public SynthClip Synthesize(SynthSpec spec) => new(Invoke(AudioSelector.SYNTHESIZE_SPEC, spec.Packed, values: spec.Values).Integer);
    public SynthClip Synthesize(SynthPreset preset, uint seed = 0)
    { CheckPreset(preset); return new(Invoke(AudioSelector.SYNTHESIZE_PRESET, Pack(preset, seed)).Integer); }
    public void ReleaseClip(SynthClip clip) => Invoke(AudioSelector.RELEASE_CLIP, clip.Handle);
    public void PlaySynth2D(SynthSpec spec, string bus = "UI") => Invoke(AudioSelector.PLAY_SYNTH_2D, spec.Packed, values: spec.Values, text: [bus]);
    public void PlayClip2D(SynthClip clip, string bus = "UI") => Invoke(AudioSelector.PLAY_CLIP_2D, clip.Handle, text: [bus]);
    public void PlayClipAtPoint(SynthClip clip, Vector3 position, float volume = 1f) => Invoke(AudioSelector.PLAY_CLIP_AT_POINT, clip.Handle, values: [position.X, position.Y, position.Z, volume]);
    public bool UpdateLoop(AudioLoop loop, string path, float volume, float pitch = 1f, AudioLoopSettings settings = default)
    {
        ArgumentNullException.ThrowIfNull(loop);
        AudioLoopSettings effective = settings.Effective;
        NativeServiceResult result = Invoke(AudioSelector.UPDATE_LOOP, loop.Handle, values: [volume, pitch, effective.SpatialBlend, effective.MinDistance, effective.MaxDistance], text: [path, effective.Label, effective.Bus]);
        if (!result.Flag) return false;
        if (result.ValueCount != 0 || result.Text.Length != 1 || !long.TryParse(result.Text[0], System.Globalization.NumberStyles.None,
            System.Globalization.CultureInfo.InvariantCulture, out long handle)) throw new InvalidOperationException("Invalid AudioLoop response.");
        loop.Handle = handle; loop.Owner = this; return true;
    }
    public bool StopLoop(AudioLoop loop) { ArgumentNullException.ThrowIfNull(loop); return Invoke(AudioSelector.STOP_LOOP, loop.Handle).Flag; }
    public void ReleaseLoop(AudioLoop loop)
    { ArgumentNullException.ThrowIfNull(loop); Invoke(AudioSelector.RELEASE_LOOP, loop.Handle); loop.Handle = 0; loop.Owner = null; }
    internal bool LoopIsValid(AudioLoop loop) => Invoke(AudioSelector.IS_LOOP_VALID, loop.Handle).Flag;
    internal static long Pack(SynthPreset preset, uint seed) => unchecked((long)(((ulong)preset << 32) | seed));
    internal static void CheckPreset(SynthPreset preset) { if ((uint)preset > 6) throw new ArgumentOutOfRangeException(nameof(preset)); }
}

/// @note 所有者の widget を各操作で解決するサービス。型付き Component の保持寿命とは区別する。
public sealed class UI
{
    internal UI(GameObject owner) { m_owner = owner; }
    readonly GameObject m_owner;
    NativeServiceResult Invoke<TSelector>(TSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default) where TSelector : unmanaged, Enum
        => OwnerServiceCall.Invoke(m_owner, selector, integer, values, text);
    [ApiContract(Call = "read")]
    public bool WasClicked() => Invoke(UISelector.WAS_CLICKED).Flag;
    [ApiContract(Call = "read")]
    public bool WasHoverEnter() => Invoke(UISelector.WAS_HOVER_ENTER).Flag;
    [ApiContract(Call = "read")]
    public bool WasHoverExit() => Invoke(UISelector.WAS_HOVER_EXIT).Flag;
    [ApiContract(Call = "read")]
    public bool IsHovered() => Invoke(UISelector.IS_HOVERED).Flag;
    [ApiContract(Call = "read")]
    public bool IsPressed() => Invoke(UISelector.IS_PRESSED).Flag;
    [ApiContract(Call = "read")]
    public bool IsInteractable() => Invoke(UISelector.IS_INTERACTABLE).Flag;
    [ApiContract(Call = "read")]
    public bool IsImageEnabled() => Invoke(UISelector.IS_IMAGE_ENABLED).Flag;
    [ApiContract(Call = "read")]
    public bool IsTextEnabled() => Invoke(UISelector.IS_TEXT_ENABLED).Flag;
    [ApiContract(Call = "read")]
    public bool IsPointerOverridden() => Invoke(UISelector.IS_POINTER_OVERRIDDEN).Flag;
    [ApiContract(Call = "read")]
    public bool IsPointerOverUI() => Invoke(UISelector.IS_POINTER_OVER_UI).Flag;
    [ApiContract(Call = "read")]
    public int GetButtonPhase() => Invoke(UISelector.GET_BUTTON_PHASE).Int32;
    [ApiContract(Call = "read")]
    public Vector2 GetCanvasMousePosition() => Invoke(UISelector.GET_CANVAS_MOUSE_POSITION).Vector2;
    [ApiContract(Call = "read")]
    public float GetImageFillAmount() => Invoke(UISelector.GET_IMAGE_FILL_AMOUNT).Scalar;
    [ApiContract(Call = "read")]
    public Vector4 GetImageColor() => Invoke(UISelector.GET_IMAGE_COLOR).Vector4;
    [ApiContract(Call = "read")]
    public string GetText() => Invoke(UISelector.GET_TEXT).String;
    [ApiContract(Call = "read")]
    public Vector4 GetTextColor() => Invoke(UISelector.GET_TEXT_COLOR).Vector4;
    [ApiContract(Call = "read")]
    public GameObject? GetFocus() => Invoke(UISelector.GET_FOCUS).GameObject;
    public void SetButtonInteractable(bool interactable) => Invoke(UISelector.SET_BUTTON_INTERACTABLE, interactable ? 1 : 0);
    public void SetImageColor(Vector4 color) => Invoke(UISelector.SET_IMAGE_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    public void SetText(string text) => Invoke(UISelector.SET_TEXT, text: [text]);
    public void SetTextColor(Vector4 color) => Invoke(UISelector.SET_TEXT_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    public void SetCanvasSortOrder(int order) => Invoke(UISelector.SET_CANVAS_SORT_ORDER, (long)order);
    public void SetPointer(Vector2 position, bool pressed) => Invoke(UISelector.SET_POINTER, pressed ? 1 : 0, values: [position.X, position.Y]);
    public void ClearPointer() => Invoke(UISelector.CLEAR_POINTER);
    public void SetImageSpriteRect(float x, float y, float width, float height, float textureWidth, float textureHeight) => Invoke(UISelector.SET_IMAGE_SPRITE_RECT, values: [x, y, width, height, textureWidth, textureHeight]);
    public void SetImageTexture(string path) => Invoke(UISelector.SET_IMAGE_TEXTURE, text: [path]);
    public void SetImageFillAmount(float amount) => Invoke(UISelector.SET_IMAGE_FILL_AMOUNT, values: [amount]);
    public void SetImageEnabled(bool enabled) => Invoke(UISelector.SET_IMAGE_ENABLED, enabled ? 1 : 0);
    public void SetTextEnabled(bool enabled) => Invoke(UISelector.SET_TEXT_ENABLED, enabled ? 1 : 0);
    [ApiContract(Call = "read")]
    public float GetSliderValue() => Invoke(UISelector.GET_SLIDER_VALUE).Scalar;
    public void SetSliderValue(float value) => Invoke(UISelector.SET_SLIDER_VALUE, values: [value]);
    [ApiContract(Call = "read")]
    public bool WasSliderChanged() => Invoke(UISelector.WAS_SLIDER_CHANGED).Flag;
    public void SetSliderRange(float minimum, float maximum) => Invoke(UISelector.SET_SLIDER_RANGE, values: [minimum, maximum]);
    public void SetSliderInteractable(bool interactable) => Invoke(UISelector.SET_SLIDER_INTERACTABLE, interactable ? 1 : 0);
    [ApiContract(Call = "read")]
    public bool IsToggleOn() => Invoke(UISelector.IS_TOGGLE_ON).Flag;
    public void SetToggleOn(bool isOn) => Invoke(UISelector.SET_TOGGLE_ON, isOn ? 1 : 0);
    [ApiContract(Call = "read")]
    public bool WasToggleChanged() => Invoke(UISelector.WAS_TOGGLE_CHANGED).Flag;
    public void SetToggleInteractable(bool interactable) => Invoke(UISelector.SET_TOGGLE_INTERACTABLE, interactable ? 1 : 0);
    [ApiContract(Call = "read")]
    public Vector2 GetScrollPosition() => Invoke(UISelector.GET_SCROLL_POSITION).Vector2;
    public void SetScrollPosition(Vector2 position) => Invoke(UISelector.SET_SCROLL_POSITION, values: [position.X, position.Y]);
    public void SetScrollContentSize(Vector2 size) => Invoke(UISelector.SET_SCROLL_CONTENT_SIZE, values: [size.X, size.Y]);
    [ApiContract(Call = "read")]
    public bool WasScrollChanged() => Invoke(UISelector.WAS_SCROLL_CHANGED).Flag;
    [ApiContract(Call = "read")]
    public string GetFieldText() => Invoke(UISelector.GET_FIELD_TEXT).String;
    public void SetFieldText(string text) => Invoke(UISelector.SET_FIELD_TEXT, text: [text]);
    [ApiContract(Call = "read")]
    public bool WasFieldChanged() => Invoke(UISelector.WAS_FIELD_CHANGED).Flag;
    [ApiContract(Call = "read")]
    public bool WasSubmitted() => Invoke(UISelector.WAS_SUBMITTED).Flag;
    [ApiContract(Call = "read")]
    public bool IsFieldFocused() => Invoke(UISelector.IS_FIELD_FOCUSED).Flag;
    public void SetFieldFocused(bool focused) => Invoke(UISelector.SET_FIELD_FOCUSED, focused ? 1 : 0);
    [ApiContract(Call = "read")]
    public float GetGroupAlpha() => Invoke(UISelector.GET_GROUP_ALPHA).Scalar;
    public void SetGroupAlpha(float alpha) => Invoke(UISelector.SET_GROUP_ALPHA, values: [alpha]);
    public void SetGroupInteractable(bool interactable) => Invoke(UISelector.SET_GROUP_INTERACTABLE, interactable ? 1 : 0);
    public void SetGroupBlocksRaycasts(bool blocks) => Invoke(UISelector.SET_GROUP_BLOCKS_RAYCASTS, blocks ? 1 : 0);
    public void SetFocus() => Invoke(UISelector.SET_FOCUS);
    [ApiContract(Call = "read")]
    public bool IsFocused() => Invoke(UISelector.IS_FOCUSED).Flag;
    public void ClearFocus() => Invoke(UISelector.CLEAR_FOCUS);
    [ApiContract(Call = "read")]
    public bool IsDragging() => Invoke(UISelector.IS_DRAGGING).Flag;
    [ApiContract(Call = "read")]
    public bool WasDropped() => Invoke(UISelector.WAS_DROPPED).Flag;
    [ApiContract(Call = "read")]
    public GameObject? GetDropTarget() => Invoke(UISelector.GET_DROP_TARGET).GameObject;
    [ApiContract(Call = "read")]
    public bool WasReceived() => Invoke(UISelector.WAS_RECEIVED).Flag;
    [ApiContract(Call = "read")]
    public GameObject? GetReceivedFrom() => Invoke(UISelector.GET_RECEIVED_FROM).GameObject;
    [ApiContract(Call = "read")]
    public string GetReceivedPayload() => Invoke(UISelector.GET_RECEIVED_PAYLOAD).String;
    [ApiContract(Call = "read")]
    public bool IsDropHovered() => Invoke(UISelector.IS_DROP_HOVERED).Flag;
    public void SetVisibleCharacters(int count) => Invoke(UISelector.SET_VISIBLE_CHARACTERS, (long)count);
    [ApiContract(Call = "read")]
    public int GetVisibleCharacters() => Invoke(UISelector.GET_VISIBLE_CHARACTERS).Int32;
    [ApiContract(Call = "read")]
    public int GetCharacterCount() => Invoke(UISelector.GET_CHARACTER_COUNT).Int32;
    public void SetMaterial(string path) => Invoke(UISelector.SET_MATERIAL, text: [path]);
    public void SetMaterialFloat(string parameter, float value) => Invoke(UISelector.SET_MATERIAL_FLOAT, values: [value], text: [parameter]);
    public void SetMaterialVector2(string parameter, float x, float y) => Invoke(UISelector.SET_MATERIAL_VECTOR2, values: [x, y], text: [parameter]);
    public void SetMaterialVector4(string parameter, Vector4 value) => Invoke(UISelector.SET_MATERIAL_VECTOR4, values: [value.X, value.Y, value.Z, value.W], text: [parameter]);
    public void SetMaterialColor(string parameter, Vector4 color) => Invoke(UISelector.SET_MATERIAL_COLOR, values: [color.X, color.Y, color.Z, color.W], text: [parameter]);
    public void SetMaterialTexture(string slot, string texturePath) => Invoke(UISelector.SET_MATERIAL_TEXTURE, text: [slot, texturePath]);
    public void ClearMaterialOverride(string parameter) => Invoke(UISelector.CLEAR_MATERIAL_OVERRIDE, text: [parameter]);
    public void ClearMaterialOverrides() => Invoke(UISelector.CLEAR_MATERIAL_OVERRIDES);
    [ApiContract(Call = "read")]
    public bool HasMaterialOverride(string parameter) => Invoke(UISelector.HAS_MATERIAL_OVERRIDE, text: [parameter]).Flag;
    [ApiContract(Call = "read")]
    public GameObject? Find(string childName) => Invoke(UISelector.FIND_CHILD, text: [childName]).GameObject;
    public bool TryGetCanvasSize(out Vector2 size)
    {
        NativeServiceResult result = Invoke(UISelector.TRY_GET_CANVAS_SIZE);
        if (!result.Flag) { size = default; return false; }
        size = result.Vector2; return true;
    }
    [ApiContract(Call = "read", Summary = "World/camera-space UI occlusion against opaque scene meshes.")]
    public CanvasDepthMode GetCanvasDepthMode() => (CanvasDepthMode)Invoke(UISelector.GET_CANVAS_DEPTH_MODE).Integer;
    public void SetCanvasDepthMode(CanvasDepthMode mode) => Invoke(UISelector.SET_CANVAS_DEPTH_MODE, (long)mode);
    [ApiContract(Call = "read", Units = "m")]
    public float GetCanvasSurfaceOffset() => Invoke(UISelector.GET_CANVAS_SURFACE_OFFSET).Scalar;
    [ApiContract(ParameterUnits = new[] { "metres=m" }, Summary = "Offset toward the canvas front (-local Z); valid range -1..1 metres.")]
    public void SetCanvasSurfaceOffset(float metres) => Invoke(UISelector.SET_CANVAS_SURFACE_OFFSET, values: [metres]);
}

/// @note pool や Type を保持せず、現在の callback と所有者寿命を同期検証する。
internal static class OwnerServiceCall
{
    /// @brief 契約 (ManagedServiceSelectors.inl) が宣言する selector を名前で呼ぶ。サービス番号・素の番号・読み取りかは selector の型と値から決まる。
    internal static NativeServiceResult Invoke<TSelector>(GameObject owner, TSelector selector, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text, GameObject? related = null) where TSelector : unmanaged, Enum
    {
        ManagedServiceSelectors.Describe(selector, out uint service, out uint number, out bool read);
        return Invoke(owner, service, number, read, integer, values, text, related);
    }
    internal static NativeServiceResult Invoke(GameObject owner, uint service, uint method, bool readOnly, long integer,
        ReadOnlySpan<float> values, ReadOnlySpan<string> text, GameObject? related)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope();
        if (owner.SceneLifetime != scope.SceneLifetime || !scope.Bridge.IsAlive(scope, owner.ObjectId))
            throw new InvalidOperationException("The service owner lifetime has expired.");
        foreach (float value in values) if (!float.IsFinite(value)) throw new ArgumentOutOfRangeException(nameof(values));
        foreach (string value in text) ArgumentNullException.ThrowIfNull(value);
        if (related is not null && related.SceneLifetime != scope.SceneLifetime)
            throw new InvalidOperationException("The reference belongs to another scene.");
        return scope.Bridge.InvokeService(scope, owner.ObjectId, service, method, integer, values, text, related, readOnly);
    }
}
public sealed class Camera : NativeComponent
{
    internal Camera(GameObject owner, ulong lifetimeToken = 0) : base(owner, 8, lifetimeToken) { }
    public void SetAsMain() => Invoke(CameraSelector.SET_AS_MAIN);
    [ApiContract(ParameterUnits = new[] { "fovY=deg" })]
    public void SetFOV(float fovY) => Invoke(CameraSelector.SET_FOV, values: [fovY]);
    public void SetAspectRatio(float aspectRatio) => Invoke(CameraSelector.SET_ASPECT_RATIO, values: [aspectRatio]);
    [ApiContract(ParameterUnits = new[] { "nearZ=m", "farZ=m" }, Summary = "Sets the perspective near and far clipping planes.", Failure = "requires_finite_positive_near_and_far_greater_than_near; invalid_scope_or_component_throws")]
    public void SetNearFar(float nearZ, float farZ) => Invoke(CameraSelector.SET_NEAR_FAR, values: [nearZ, farZ]);
    public void SetCullingMask(uint mask) => Invoke(CameraSelector.SET_CULLING_MASK, (long)mask);
    public void SetBackgroundColor(Vector4 color) => Invoke(CameraSelector.SET_BACKGROUND_COLOR, values: [color.X, color.Y, color.Z, color.W]);
    public void SetClearMode(CameraClearMode mode) => Invoke(CameraSelector.SET_CLEAR_MODE, (long)mode);
    [ApiContract(Units = "xy_px_z_DirectX_depth", ParameterUnits = new[] { "worldPosition=m" }, Coordinate = "top_left_screen_pixels", ParameterCoordinates = new[] { "worldPosition=world" }, Call = "read")]
    public Vector3 WorldToScreenPoint(Vector3 worldPosition) => Invoke(CameraSelector.WORLD_TO_SCREEN_POINT, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]).Vector3;
    [ApiContract(Units = "m", Coordinate = "world", ParameterCoordinates = new[] { "screenPosition=top_left_screen_pixels_with_DirectX_depth" }, ParameterUnits = new[] { "screenPosition=xy_px_z_DirectX_depth" }, Call = "read")]
    public Vector3 ScreenToWorldPoint(Vector3 screenPosition) => Invoke(CameraSelector.SCREEN_TO_WORLD_POINT, values: [screenPosition.X, screenPosition.Y, screenPosition.Z]).Vector3;
    [ApiContract(Units = "deg", Coordinate = "not_applicable", Call = "read")]
    public float GetFOV() => Invoke(CameraSelector.GET_FOV).Scalar;
    [ApiContract(Units = "m", Coordinate = "not_applicable", Call = "read")]
    public float GetNearZ() => Invoke(CameraSelector.GET_NEAR_Z).Scalar;
    [ApiContract(Units = "m", Coordinate = "not_applicable", Call = "read")]
    public float GetFarZ() => Invoke(CameraSelector.GET_FAR_Z).Scalar;
    [ApiContract(Call = "read")]
    public float GetAspectRatio() => Invoke(CameraSelector.GET_ASPECT_RATIO).Scalar;
    public uint GetCullingMask() => checked((uint)Invoke(CameraSelector.GET_CULLING_MASK).Integer);
    [ApiContract(Call = "read")]
    public Vector4 GetBackgroundColor() => Invoke(CameraSelector.GET_BACKGROUND_COLOR).Vector4;
    public CameraClearMode GetClearMode() => (CameraClearMode)Invoke(CameraSelector.GET_CLEAR_MODE).Int32;
    [ApiContract(Call = "read")]
    public bool IsMain() => Invoke(CameraSelector.IS_MAIN).Flag;
    [ApiContract(Call = "read")]
    public bool IsVisible(Vector3 worldPosition) => Invoke(CameraSelector.IS_VISIBLE, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]).Flag;
    public Ray ScreenPointToRay(float x, float y) => Ray.From(Invoke(CameraSelector.SCREEN_POINT_TO_RAY, values: [x, y]));
    [ApiContract(ParameterUnits = new[] { "worldPosition=m", "viewport=xy_ratio_z_DirectX_depth" }, ParameterCoordinates = new[] { "worldPosition=world", "viewport=top_left_viewport_uv_and_DirectX_depth" }, Summary = "Converts world position to viewport coordinates.", Returns = "False when the native conversion cannot produce a point; the output is set to zero.", Failure = "false_sets_viewport_to_zero; invalid_scope_lifetime_component_or_nonfinite_argument_throws", Call = "read")]
    public bool TryWorldToViewportPoint(Vector3 worldPosition, out Vector3 viewport)
    {
        NativeServiceResult result = Invoke(CameraSelector.TRY_WORLD_TO_VIEWPORT_POINT, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
        if (!result.Flag) { viewport = default; return false; }
        viewport = result.Vector3; return true;
    }
    [ApiContract(ParameterUnits = new[] { "uv=ratio", "depth=m", "worldPosition=m" }, ParameterCoordinates = new[] { "uv=top_left_viewport_uv", "worldPosition=world" }, Summary = "Unprojects viewport UV at a forward distance in metres, not DirectX depth.", Returns = "False when the native conversion cannot produce a point; the output is set to zero.", Failure = "false_sets_worldPosition_to_zero; invalid_scope_lifetime_component_or_nonfinite_argument_throws", Call = "read")]
    public bool TryViewportToWorldPoint(Vector2 uv, float depth, out Vector3 worldPosition)
    {
        NativeServiceResult result = Invoke(CameraSelector.TRY_VIEWPORT_TO_WORLD_POINT, values: [uv.X, uv.Y, depth]);
        if (!result.Flag) { worldPosition = default; return false; }
        worldPosition = result.Vector3; return true;
    }
}

/// @note 位置は world m、速度は m/s、角速度は degree/s。Warp は子孫まで即時同期し、実 body がある場合は FixedUpdate のみ。
public sealed class NavMeshAgent : NativeComponent
{
    internal NavMeshAgent(GameObject owner, ulong lifetimeToken = 0) : base(owner, 9, lifetimeToken) { }
    public void SetDestination(Vector3 worldPosition) => Invoke(NavMeshAgentSelector.SET_DESTINATION, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
    public void CancelPath() => Invoke(NavMeshAgentSelector.CANCEL_PATH);
    public void Pause() => Invoke(NavMeshAgentSelector.PAUSE);
    public void Resume() => Invoke(NavMeshAgentSelector.RESUME);
    [ApiContract(ParameterUnits = new[] { "worldPosition=m" }, ParameterCoordinates = new[] { "worldPosition=world" }, Failure = "finite_world_position_required; target_with_enabled_RigidBody_requires_FixedUpdate; bodyless_target_accepts_live_Play_callback")]
    public void Warp(Vector3 worldPosition) => Invoke(NavMeshAgentSelector.WARP, values: [worldPosition.X, worldPosition.Y, worldPosition.Z]);
    public void SetTarget(GameObject target, float repathInterval = 0.5f) => Invoke(NavMeshAgentSelector.SET_TARGET, values: [repathInterval], related: target);
    public void ClearTarget() => Invoke(NavMeshAgentSelector.CLEAR_TARGET);
    [ApiContract(Call = "read")]
    public bool IsFollowingTarget() => Invoke(NavMeshAgentSelector.IS_FOLLOWING_TARGET).Flag;
    public void BakeNavMesh() => Invoke(NavMeshAgentSelector.BAKE_NAV_MESH);
    [ApiContract(Call = "read")]
    public bool IsPaused() => Invoke(NavMeshAgentSelector.IS_PAUSED).Flag;
    [ApiContract(Call = "read")]
    public bool IsMoving() => Invoke(NavMeshAgentSelector.IS_MOVING).Flag;
    [ApiContract(Call = "read")]
    public bool HasPath() => Invoke(NavMeshAgentSelector.HAS_PATH).Flag;
    [ApiContract(Call = "read")]
    public bool HasArrived() => Invoke(NavMeshAgentSelector.HAS_ARRIVED).Flag;
    [ApiContract(Call = "read")]
    public bool IsStuck() => Invoke(NavMeshAgentSelector.IS_STUCK).Flag;
    [ApiContract(Call = "read")]
    public float GetRemainingDistance() => Invoke(NavMeshAgentSelector.GET_REMAINING_DISTANCE).Scalar;
    [ApiContract(Units = "m/s", Call = "read")]
    public Vector3 GetVelocity() => Invoke(NavMeshAgentSelector.GET_VELOCITY).Vector3;
    [ApiContract(Units = "not_applicable", ParameterUnits = new[] { "speed=m/s" })]
    public void SetSpeed(float speed) => Invoke(NavMeshAgentSelector.SET_SPEED, values: [speed]);
    [ApiContract(Units = "m/s", Call = "read")]
    public float GetSpeed() => Invoke(NavMeshAgentSelector.GET_SPEED).Scalar;
    [ApiContract(ParameterUnits = new[] { "degreesPerSecond=deg/s" })]
    public void SetAngularSpeed(float degreesPerSecond) => Invoke(NavMeshAgentSelector.SET_ANGULAR_SPEED, values: [degreesPerSecond]);
    [ApiContract(Units = "deg/s", Call = "read")]
    public float GetAngularSpeed() => Invoke(NavMeshAgentSelector.GET_ANGULAR_SPEED).Scalar;
    [ApiContract(Call = "read")]
    public Vector3 GetDestination() => Invoke(NavMeshAgentSelector.GET_DESTINATION).Vector3;
    [ApiContract(Call = "read")]
    public float GetStoppingDistance() => Invoke(NavMeshAgentSelector.GET_STOPPING_DISTANCE).Scalar;
    public void SetStoppingDistance(float distance) => Invoke(NavMeshAgentSelector.SET_STOPPING_DISTANCE, values: [distance]);
    [ApiContract(Call = "read")]
    public int GetAreaMask() => Invoke(NavMeshAgentSelector.GET_AREA_MASK).Int32;
    public void SetAreaMask(int mask) => Invoke(NavMeshAgentSelector.SET_AREA_MASK, (long)mask);
    [ApiContract(Call = "read")]
    public bool CanSeeTarget() => Invoke(NavMeshAgentSelector.CAN_SEE_TARGET).Flag;
    [ApiContract(Call = "read")]
    public GameObject? GetDetectedTarget() => Invoke(NavMeshAgentSelector.GET_DETECTED_TARGET).GameObject;
}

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

public enum SynthWave : uint { SINE = 0, SQUARE = 1, SAW = 2, TRIANGLE = 3, NOISE = 4 }
public enum SynthPreset : uint { PICKUP = 0, LASER = 1, EXPLOSION = 2, POWER_UP = 3, HIT = 4, JUMP = 5, BLIP = 6 }
/// @note 純粋な効果音パラメーター。秒・Hz・波形値域は既存自作 Synth と同じ。保存 codec は対象外。
public struct SynthSpec
{
    public SynthSpec() { Wave = SynthWave.SQUARE; Attack = 0f; Sustain = 0.1f; Decay = 0.2f; Punch = 0f; StartFrequency = 440f; MinFrequency = 0f; Slide = 0f; VibratoDepth = 0f; VibratoRate = 0f; DutyCycle = 0.5f; DutySweep = 0f; LowPassCutoff = 1f; LowPassSweep = 0f; HighPassCutoff = 0f; BitCrush = 0f; RepeatRate = 0f; ArpeggioMod = 0f; Amplitude = 0.5f; Seed = 0; SampleRate = 0; }
    public SynthWave Wave;
    public float Attack;
    public float Sustain;
    public float Decay;
    public float Punch;
    public float StartFrequency;
    public float MinFrequency;
    public float Slide;
    public float VibratoDepth;
    public float VibratoRate;
    public float DutyCycle;
    public float DutySweep;
    public float LowPassCutoff;
    public float LowPassSweep;
    public float HighPassCutoff;
    public float BitCrush;
    public float RepeatRate;
    public float ArpeggioMod;
    public float Amplitude;
    public uint Seed;
    public uint SampleRate;
    internal long Packed => unchecked((long)(((ulong)SampleRate << 32) | Seed));
    internal float[] Values => [(float)Wave, Attack, Sustain, Decay, Punch, StartFrequency, MinFrequency, Slide, VibratoDepth, VibratoRate, DutyCycle, DutySweep, LowPassCutoff, LowPassSweep, HighPassCutoff, BitCrush, RepeatRate, ArpeggioMod, Amplitude];
    internal static SynthSpec From(NativeServiceResult result)
    {
        if (result.ValueCount != 19 || result.Value(0) < 0f || result.Value(0) > 4f || MathF.Truncate(result.Value(0)) != result.Value(0))
            throw new InvalidOperationException("Invalid SynthSpec response.");
        ulong packed = unchecked((ulong)result.Integer);
        return new() { Wave = (SynthWave)result.Value(0), Attack = result.Value(1), Sustain = result.Value(2), Decay = result.Value(3), Punch = result.Value(4), StartFrequency = result.Value(5), MinFrequency = result.Value(6), Slide = result.Value(7), VibratoDepth = result.Value(8), VibratoRate = result.Value(9), DutyCycle = result.Value(10), DutySweep = result.Value(11), LowPassCutoff = result.Value(12), LowPassSweep = result.Value(13), HighPassCutoff = result.Value(14), BitCrush = result.Value(15), RepeatRate = result.Value(16), ArpeggioMod = result.Value(17), Amplitude = result.Value(18), Seed = (uint)packed, SampleRate = (uint)(packed >> 32) };
    }
}
/// @note ハンドル非零は生成成功を示す。操作時は Scene・Script 世代・所有者を再照合し、Release/Play 終了後は再利用しない。
public readonly struct SynthClip
{
    internal SynthClip(long handle) { Handle = handle; }
    internal long Handle { get; }
    public bool IsValid => Handle != 0;
}
/// @note 所属 Script 専用の独立ループ。無効化・破棄・リロードで失効する。保存はしない。
public sealed class AudioLoop
{
    internal long Handle;
    internal ScriptAudio? Owner;
    public bool IsValid => Owner is not null && Owner.LoopIsValid(this);
}
public readonly struct AudioLoopSettings
{
    public AudioLoopSettings(string label = "Loop", string bus = "SE", float spatialBlend = 1f, float minDistance = 2f, float maxDistance = 22f)
    { Label = label; Bus = bus; SpatialBlend = spatialBlend; MinDistance = minDistance; MaxDistance = maxDistance; m_initialized = true; }
    readonly bool m_initialized;
    public string Label { get; }
    public string Bus { get; }
    public float SpatialBlend { get; }
    public float MinDistance { get; }
    public float MaxDistance { get; }
    internal AudioLoopSettings Effective => m_initialized ? this : new("Loop", "SE", 1f, 2f, 22f);
}

public sealed class UIText : NativeComponent
{
    internal UIText(GameObject owner, ulong lifetimeToken = 0) : base(owner, 11, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsTextEnabled() => WidgetUI().IsTextEnabled();
    [ApiContract(Call = "read")]
    public string GetText() => WidgetUI().GetText();
    [ApiContract(Call = "read")]
    public Vector4 GetTextColor() => WidgetUI().GetTextColor();
    public void SetText(string text) => WidgetUI().SetText(text);
    public void SetTextColor(Vector4 color) => WidgetUI().SetTextColor(color);
    public void SetTextEnabled(bool enabled) => WidgetUI().SetTextEnabled(enabled);
    public void SetVisibleCharacters(int count) => WidgetUI().SetVisibleCharacters(count);
    [ApiContract(Call = "read")]
    public int GetVisibleCharacters() => WidgetUI().GetVisibleCharacters();
    [ApiContract(Call = "read")]
    public int GetCharacterCount() => WidgetUI().GetCharacterCount();
}
public sealed class UIImage : NativeComponent
{
    internal UIImage(GameObject owner, ulong lifetimeToken = 0) : base(owner, 12, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsImageEnabled() => WidgetUI().IsImageEnabled();
    [ApiContract(Call = "read")]
    public float GetImageFillAmount() => WidgetUI().GetImageFillAmount();
    [ApiContract(Call = "read")]
    public Vector4 GetImageColor() => WidgetUI().GetImageColor();
    public void SetImageColor(Vector4 color) => WidgetUI().SetImageColor(color);
    public void SetImageSpriteRect(float x, float y, float width, float height, float textureWidth, float textureHeight) => WidgetUI().SetImageSpriteRect(x, y, width, height, textureWidth, textureHeight);
    public void SetImageTexture(string path) => WidgetUI().SetImageTexture(path);
    public void SetImageFillAmount(float amount) => WidgetUI().SetImageFillAmount(amount);
    public void SetImageEnabled(bool enabled) => WidgetUI().SetImageEnabled(enabled);
}
public sealed class UIButton : NativeComponent
{
    internal UIButton(GameObject owner, ulong lifetimeToken = 0) : base(owner, 13, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool WasClicked() => WidgetUI().WasClicked();
    [ApiContract(Call = "read")]
    public bool WasHoverEnter() => WidgetUI().WasHoverEnter();
    [ApiContract(Call = "read")]
    public bool WasHoverExit() => WidgetUI().WasHoverExit();
    [ApiContract(Call = "read")]
    public bool IsHovered() => WidgetUI().IsHovered();
    [ApiContract(Call = "read")]
    public bool IsPressed() => WidgetUI().IsPressed();
    [ApiContract(Call = "read")]
    public bool IsInteractable() => WidgetUI().IsInteractable();
    [ApiContract(Call = "read")]
    public int GetButtonPhase() => WidgetUI().GetButtonPhase();
    public void SetButtonInteractable(bool interactable) => WidgetUI().SetButtonInteractable(interactable);
    public void SetFocus() => WidgetUI().SetFocus();
    [ApiContract(Call = "read")]
    public bool IsFocused() => WidgetUI().IsFocused();
    public void ClearFocus() => WidgetUI().ClearFocus();
}
public enum CanvasDepthMode { SceneDepth = 0, AlwaysOnTop = 1 }

public sealed class Canvas : NativeComponent
{
    internal Canvas(GameObject owner, ulong lifetimeToken = 0) : base(owner, 14, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public Vector2 GetCanvasMousePosition() => WidgetUI().GetCanvasMousePosition();
    public void SetCanvasSortOrder(int order) => WidgetUI().SetCanvasSortOrder(order);
    public bool TryGetCanvasSize(out Vector2 size) => WidgetUI().TryGetCanvasSize(out size);
    [ApiContract(Call = "read")]
    public CanvasDepthMode GetDepthMode() => WidgetUI().GetCanvasDepthMode();
    public void SetDepthMode(CanvasDepthMode mode) => WidgetUI().SetCanvasDepthMode(mode);
    [ApiContract(Call = "read", Units = "m")]
    public float GetSurfaceOffset() => WidgetUI().GetCanvasSurfaceOffset();
    [ApiContract(ParameterUnits = new[] { "metres=m" }, Summary = "Metres toward the canvas front (-local Z), -1..1.")]
    public void SetSurfaceOffset(float metres) => WidgetUI().SetCanvasSurfaceOffset(metres);
}
public sealed class Slider : NativeComponent
{
    internal Slider(GameObject owner, ulong lifetimeToken = 0) : base(owner, 20, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public float GetSliderValue() => WidgetUI().GetSliderValue();
    public void SetSliderValue(float value) => WidgetUI().SetSliderValue(value);
    [ApiContract(Call = "read")]
    public bool WasSliderChanged() => WidgetUI().WasSliderChanged();
    public void SetSliderRange(float minimum, float maximum) => WidgetUI().SetSliderRange(minimum, maximum);
    public void SetSliderInteractable(bool interactable) => WidgetUI().SetSliderInteractable(interactable);
}
public sealed class Toggle : NativeComponent
{
    internal Toggle(GameObject owner, ulong lifetimeToken = 0) : base(owner, 21, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsToggleOn() => WidgetUI().IsToggleOn();
    public void SetToggleOn(bool isOn) => WidgetUI().SetToggleOn(isOn);
    [ApiContract(Call = "read")]
    public bool WasToggleChanged() => WidgetUI().WasToggleChanged();
    public void SetToggleInteractable(bool interactable) => WidgetUI().SetToggleInteractable(interactable);
}
public sealed class ScrollView : NativeComponent
{
    internal ScrollView(GameObject owner, ulong lifetimeToken = 0) : base(owner, 22, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public Vector2 GetScrollPosition() => WidgetUI().GetScrollPosition();
    public void SetScrollPosition(Vector2 position) => WidgetUI().SetScrollPosition(position);
    public void SetScrollContentSize(Vector2 size) => WidgetUI().SetScrollContentSize(size);
    [ApiContract(Call = "read")]
    public bool WasScrollChanged() => WidgetUI().WasScrollChanged();
}
public sealed class TextField : NativeComponent
{
    internal TextField(GameObject owner, ulong lifetimeToken = 0) : base(owner, 23, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public string GetFieldText() => WidgetUI().GetFieldText();
    public void SetFieldText(string text) => WidgetUI().SetFieldText(text);
    [ApiContract(Call = "read")]
    public bool WasFieldChanged() => WidgetUI().WasFieldChanged();
    [ApiContract(Call = "read")]
    public bool WasSubmitted() => WidgetUI().WasSubmitted();
    [ApiContract(Call = "read")]
    public bool IsFieldFocused() => WidgetUI().IsFieldFocused();
    public void SetFieldFocused(bool focused) => WidgetUI().SetFieldFocused(focused);
}
public sealed class CanvasGroup : NativeComponent
{
    internal CanvasGroup(GameObject owner, ulong lifetimeToken = 0) : base(owner, 24, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public float GetGroupAlpha() => WidgetUI().GetGroupAlpha();
    public void SetGroupAlpha(float alpha) => WidgetUI().SetGroupAlpha(alpha);
    public void SetGroupInteractable(bool interactable) => WidgetUI().SetGroupInteractable(interactable);
    public void SetGroupBlocksRaycasts(bool blocks) => WidgetUI().SetGroupBlocksRaycasts(blocks);
}
public sealed class Draggable : NativeComponent
{
    internal Draggable(GameObject owner, ulong lifetimeToken = 0) : base(owner, 25, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool IsDragging() => WidgetUI().IsDragging();
    [ApiContract(Call = "read")]
    public bool WasDropped() => WidgetUI().WasDropped();
    [ApiContract(Call = "read")]
    public GameObject? GetDropTarget() => WidgetUI().GetDropTarget();
}
public sealed class DropTarget : NativeComponent
{
    internal DropTarget(GameObject owner, ulong lifetimeToken = 0) : base(owner, 26, lifetimeToken) { }
    [ApiContract(Call = "read")]
    public bool WasReceived() => WidgetUI().WasReceived();
    [ApiContract(Call = "read")]
    public GameObject? GetReceivedFrom() => WidgetUI().GetReceivedFrom();
    [ApiContract(Call = "read")]
    public string GetReceivedPayload() => WidgetUI().GetReceivedPayload();
    [ApiContract(Call = "read")]
    public bool IsDropHovered() => WidgetUI().IsDropHovered();
}
