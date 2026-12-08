/// @file    AudioSourceSettings.cs
/// @brief   Source-local mixing and voice allocation settings for the C# audio facade.
/// @author  Hasegawa Jin
/// @date    2026-10-11
namespace Fbzz;

public sealed partial class AudioSource
{
    /// @brief 全体の再生枠が足りないときの優先度。大きいほどループしない音が奪われにくい。次に音を鳴らし始めるときから反映される。書き込みは Play 中だけ。
    /// @note Higher values protect non-looping voices during global budget contention. Applies at next voice start.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public int Priority
    {
        get => checked((int)Invoke(AudioSelector.GET_PRIORITY).Integer);
        set => Invoke(AudioSelector.SET_PRIORITY, value);
    }
    /// @brief true ならクリップを逐次読み込みで再生する。短く繰り返す効果音は事前読み込みの PCM を使うのが普通。次に音を鳴らし始めるときから反映される。書き込みは Play 中だけ。
    /// @note Applies at next voice start. Short repeated effects usually use preloaded PCM.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Streaming
    {
        get => Invoke(AudioSelector.GET_STREAMING).Flag;
        set => Invoke(AudioSelector.SET_STREAMING, value ? 1 : 0);
    }
    /// @brief 距離に応じた高域の減衰量 (0 から 1)。範囲外の値は拒否される。書き込みは Play 中だけ。
    /// @note Normalized distance-dependent high-frequency damping, from 0 to 1.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public float AirAbsorption
    {
        get => Invoke(AudioSelector.GET_AIR_ABSORPTION).Scalar;
        set => Invoke(AudioSelector.SET_AIR_ABSORPTION, values: [value]);
    }
    /// @brief 相対速度によるピッチ変化の強さ (0 から 1)。0 で無効。範囲外の値は拒否される。書き込みは Play 中だけ。
    /// @note Relative-velocity pitch modulation, from 0 to 1. Zero disables it.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public float DopplerLevel
    {
        get => Invoke(AudioSelector.GET_DOPPLER_LEVEL).Scalar;
        set => Invoke(AudioSelector.SET_DOPPLER_LEVEL, values: [value]);
    }
    /// @brief ローパスのカットオフ (0 から 1)。1 で無加工。共有のミキサーバスには影響しない。範囲外の値は拒否される。書き込みは Play 中だけ。
    /// @note Normalized cutoff from 0 to 1; 1 is unfiltered. Does not change shared mixer buses.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public float LowPassCutoff
    {
        get => Invoke(AudioSelector.GET_LOW_PASS_CUTOFF).Scalar;
        set => Invoke(AudioSelector.SET_LOW_PASS_CUTOFF, values: [value]);
    }
    /// @brief ローパスのカットオフを現在の値から目標値へ時間をかけて変える。Play 中だけ呼べる。非有限・範囲外の引数は拒否される。
    /// @param cutoff 目標のカットオフ (0 から 1)。1 で無加工。
    /// @param seconds 補間にかける時間 [s] (シミュレーション時間)。0 以上で、0 なら即時に反映される。
    /// @note Interpolate from the current cutoff in simulation seconds. Zero seconds applies immediately.
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "seconds=seconds", "cutoff=normalized_0_1" }, Failure = "invalid_or_nonfinite_arguments_leave_settings_unchanged")]
    public void FadeLowPassTo(float cutoff, float seconds) => Invoke(AudioSelector.FADE_LOW_PASS_TO, values: [cutoff, seconds]);
}
