/// @file    ScriptAudio.cs
/// @brief   2D 音・合成音資源・所有 loop を扱う GameObject サービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @note 2D 音・合成音資源・所有 loop を扱う GameObject サービス。主 AudioSource Component を要求しない。
public sealed class ScriptAudio
{
    internal ScriptAudio(GameObject owner) { m_owner = owner; }
    readonly GameObject m_owner;
    NativeServiceResult Invoke(AudioSelector selector, long integer = 0,
        ReadOnlySpan<float> values = default, ReadOnlySpan<string> text = default)
        => OwnerServiceCall.Invoke(m_owner, selector, integer, values, text);
    /// @brief BGM が再生中か。
    [ApiContract(Call = "read")]
    public bool IsBGMPlaying() => Invoke(AudioSelector.IS_BGM_PLAYING).Flag;
    /// @brief クリップを再生せずに同期読み込みする。voice 枠は消費せず、パス由来の PCM は終了まで保持される。メインスレッド専用。
    /// @param clipPath クリップのパス。
    /// @return 読み込めたら true。失敗はログにも出る。
    public bool Preload(string clipPath) => Invoke(AudioSelector.PRELOAD, text: [clipPath]).Flag;
    /// @brief クリップを 1 度だけ、ワールド上の点から 3D で鳴らす。
    /// @param clipPath クリップのパス。
    /// @param position 音源の位置。ワールド座標 [m]。
    /// @param volume 音量。既定は 1。
    public void PlayAtPoint(string clipPath, Vector3 position, float volume = 1f) => Invoke(AudioSelector.PLAY_AT_POINT, values: [position.X, position.Y, position.Z, volume], text: [clipPath]);
    /// @brief BGM を再生する。再生中の BGM があれば、フェードでクロスフェードする。
    /// @param clipPath クリップのパス。
    /// @param loop ループ再生するか。
    /// @param fadeSeconds フェードの時間 [s]。0 なら即座に切り替える。
    public void PlayBGM(string clipPath, bool loop = true, float fadeSeconds = 0f) => Invoke(AudioSelector.PLAY_BGM, loop ? 1 : 0, values: [fadeSeconds], text: [clipPath]);
    /// @brief BGM を止める。
    /// @param fadeSeconds フェードアウトの時間 [s]。0 なら即座に止める。
    public void StopBGM(float fadeSeconds = 0f) => Invoke(AudioSelector.STOP_BGM, values: [fadeSeconds]);
    /// @brief ミキサーバスの音量を設定する。
    /// @param bus バス名。Project Settings の Audio で定義したもの。未知の名前は Master になる。
    /// @param volume 音量。
    public void SetBusVolume(string bus, float volume) => Invoke(AudioSelector.SET_BUS_VOLUME, values: [volume], text: [bus]);
    /// @brief ミキサーバスの音量を返す。
    /// @param bus バス名。
    [ApiContract(Call = "read")]
    public float GetBusVolume(string bus) => Invoke(AudioSelector.GET_BUS_VOLUME, text: [bus]).Scalar;
    /// @brief バス全体に低域通過フィルターを掛ける。水中や気絶の表現に使う。
    /// @param bus バス名。
    /// @param normalizedCutoff カットオフ (0 〜 1)。1 で無加工。
    public void SetBusLowPass(string bus, float normalizedCutoff) => Invoke(AudioSelector.SET_BUS_LOW_PASS, values: [normalizedCutoff], text: [bus]);
    /// @brief プリセットの基準パラメーターを返す。
    /// @param preset 合成音のプリセット。範囲外は ArgumentOutOfRangeException。
    /// @param seed 0 以外なら、そのシードで揺らした派生を返す。
    public SynthSpec MakeSpec(SynthPreset preset, uint seed = 0)
    { CheckPreset(preset); return SynthSpec.From(Invoke(AudioSelector.MAKE_SPEC, Pack(preset, seed))); }
    /// @brief 基準のパラメーターを揺らした派生を返す。毎回わずかに違う音を作れる。
    /// @param spec 基準のパラメーター。
    /// @param amount 揺らす割合 (0 〜 1)。範囲外は ArgumentOutOfRangeException。
    /// @param seed 乱数のシード。
    public SynthSpec MutateSpec(SynthSpec spec, float amount, uint seed)
    {
        if (!float.IsFinite(amount) || amount < 0f || amount > 1f) throw new ArgumentOutOfRangeException(nameof(amount));
        float[] values = new float[20]; spec.Values.CopyTo(values, 0); values[19] = amount;
        return SynthSpec.From(Invoke(AudioSelector.MUTATE_SPEC, spec.Packed, values: values, text: [seed.ToString(System.Globalization.CultureInfo.InvariantCulture)]));
    }
    /// @brief .synth アセットのパラメーターを可変のコピーとして取り出す。
    /// @param path .synth アセットのパス。
    /// @param spec 取り出したパラメーター。読めなければ既定値。
    /// @return 読めたら true。
    public bool LoadSpec(string path, out SynthSpec spec)
    {
        NativeServiceResult result = Invoke(AudioSelector.LOAD_SPEC, text: [path]);
        if (result.ValueCount == 0) { spec = default; return false; }
        spec = SynthSpec.From(result); return true;
    }
    /// @brief パラメーターから PCM を合成し、ハンドルを返す。同じパラメーターには同じハンドルが返るので、繰り返し鳴らす音は 1 度作って使い回す。
    /// @param spec 合成するパラメーター。
    public SynthClip Synthesize(SynthSpec spec) => new(Invoke(AudioSelector.SYNTHESIZE_SPEC, spec.Packed, values: spec.Values).Integer);
    /// @brief プリセットから PCM を合成し、ハンドルを返す。
    /// @param preset 合成音のプリセット。範囲外は ArgumentOutOfRangeException。
    /// @param seed 0 以外ならそのシードで揺らす。
    public SynthClip Synthesize(SynthPreset preset, uint seed = 0)
    { CheckPreset(preset); return new(Invoke(AudioSelector.SYNTHESIZE_PRESET, Pack(preset, seed)).Integer); }
    /// @brief 合成クリップのハンドルを手放す。呼ばなくても Play の終了時にまとめて解放される。
    /// @param clip 手放すクリップ。
    public void ReleaseClip(SynthClip clip) => Invoke(AudioSelector.RELEASE_CLIP, clip.Handle);
    /// @brief パラメーターを合成して、聞き手に依存しない 2D で 1 度だけ鳴らす。
    /// @param spec 合成するパラメーター。
    /// @param bus 送り先のバス名。既定は UI。
    public void PlaySynth2D(SynthSpec spec, string bus = "UI") => Invoke(AudioSelector.PLAY_SYNTH_2D, spec.Packed, values: spec.Values, text: [bus]);
    /// @brief 合成済みクリップを、聞き手に依存しない 2D で鳴らす。
    /// @param clip 合成済みのクリップ。
    /// @param bus 送り先のバス名。既定は UI。
    public void PlayClip2D(SynthClip clip, string bus = "UI") => Invoke(AudioSelector.PLAY_CLIP_2D, clip.Handle, text: [bus]);
    /// @brief 合成済みクリップを、ワールド上の点から 3D で鳴らす。
    /// @param clip 合成済みのクリップ。
    /// @param position 音源の位置。ワールド座標 [m]。
    /// @param volume 音量。既定は 1。
    public void PlayClipAtPoint(SynthClip clip, Vector3 position, float volume = 1f) => Invoke(AudioSelector.PLAY_CLIP_AT_POINT, clip.Handle, values: [position.X, position.Y, position.Z, volume]);
    /// @brief 独立したループ音を開始・更新する。同じクリップの更新では再生位置を戻さない。音源はこの GameObject に追従する。
    /// @param loop 操作するループのハンドル。null は ArgumentNullException。
    /// @param path クリップのパス。空文字、または volume が 0.001 以下なら停止する。
    /// @param volume 音量。
    /// @param pitch ピッチ。既定は 1。
    /// @param settings 空間化・距離減衰・バスの設定。
    /// @return 受理されたら true。非有限値や別の所有者のハンドルでは false で、変更しない。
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
    /// @brief ループ音を止める。停止は次の AudioSystem 更新で反映され、止めたハンドルは同じ所有者から再利用できる。
    /// @param loop 対象のハンドル。
    /// @return 受理されたら true。
    public bool StopLoop(AudioLoop loop) { ArgumentNullException.ThrowIfNull(loop); return Invoke(AudioSelector.STOP_LOOP, loop.Handle).Flag; }
    /// @brief ループ音の音源を手放す。同じハンドルのコピーも失効する。
    /// @param loop 対象のハンドル。
    public void ReleaseLoop(AudioLoop loop)
    { ArgumentNullException.ThrowIfNull(loop); Invoke(AudioSelector.RELEASE_LOOP, loop.Handle); loop.Handle = 0; loop.Owner = null; }
    internal bool LoopIsValid(AudioLoop loop) => Invoke(AudioSelector.IS_LOOP_VALID, loop.Handle).Flag;
    internal static long Pack(SynthPreset preset, uint seed) => unchecked((long)(((ulong)preset << 32) | seed));
    internal static void CheckPreset(SynthPreset preset) { if ((uint)preset > 6) throw new ArgumentOutOfRangeException(nameof(preset)); }
}
