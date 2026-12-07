/// @file    AudioSourceSettings.cs
/// @brief   Source-local mixing and voice allocation settings for the C# audio facade.
/// @author  Hasegawa Jin
/// @date    2026-10-11
namespace Fbzz;

public sealed partial class AudioSource
{
    /// @note Higher values protect non-looping voices during global budget contention. Applies at next voice start.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public int Priority
    {
        get => checked((int)Invoke(AudioSelector.GET_PRIORITY).Integer);
        set => Invoke(AudioSelector.SET_PRIORITY, value);
    }
    /// @note Applies at next voice start. Short repeated effects usually use preloaded PCM.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public bool Streaming
    {
        get => Invoke(AudioSelector.GET_STREAMING).Flag;
        set => Invoke(AudioSelector.SET_STREAMING, value ? 1 : 0);
    }
    /// @note Normalized distance-dependent high-frequency damping, from 0 to 1.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public float AirAbsorption
    {
        get => Invoke(AudioSelector.GET_AIR_ABSORPTION).Scalar;
        set => Invoke(AudioSelector.SET_AIR_ABSORPTION, values: [value]);
    }
    /// @note Relative-velocity pitch modulation, from 0 to 1. Zero disables it.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public float DopplerLevel
    {
        get => Invoke(AudioSelector.GET_DOPPLER_LEVEL).Scalar;
        set => Invoke(AudioSelector.SET_DOPPLER_LEVEL, values: [value]);
    }
    /// @note Normalized cutoff from 0 to 1; 1 is unfiltered. Does not change shared mixer buses.
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live", WriteRunModes = new[] { "Play" })]
    public float LowPassCutoff
    {
        get => Invoke(AudioSelector.GET_LOW_PASS_CUTOFF).Scalar;
        set => Invoke(AudioSelector.SET_LOW_PASS_CUTOFF, values: [value]);
    }
    /// @note Interpolate from the current cutoff in simulation seconds. Zero seconds applies immediately.
    [ApiContract(RunModes = new[] { "Play" }, Call = "live", ParameterUnits = new[] { "seconds=seconds", "cutoff=normalized_0_1" }, Failure = "invalid_or_nonfinite_arguments_leave_settings_unchanged")]
    public void FadeLowPassTo(float cutoff, float seconds) => Invoke(AudioSelector.FADE_LOW_PASS_TO, values: [cutoff, seconds]);
}
