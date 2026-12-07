/// @file    UIAnimator.cs
/// @brief   UIAnimator の型付き Component facade と、イージング・チャンネル。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

public enum UIEasing { LINEAR = 0, EASE_IN = 1, EASE_OUT = 2, EASE_IN_OUT = 3 }

public enum UITweenChannel { COLOR = 0, POSITION = 1, SCALE = 2, ROTATION = 3, FILL = 4, MATERIAL = 5 }

public sealed class UIAnimator : NativeComponent
{
    internal UIAnimator(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.UI_ANIMATOR, lifetimeToken) { }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(UIAnimatorSelector.GET_ENABLED).Flag; set => Invoke(UIAnimatorSelector.SET_ENABLED, value ? 1 : 0); }
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(UIAnimatorSelector.GET_IS_PLAYING).Flag;
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=linear_rgba", "to=linear_rgba", "duration=s" })]
    public void PlayColor(Vector4 from, Vector4 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_COLOR, Options(easing, loop, pingPong), [from.X, from.Y, from.Z, from.W, to.X, to.Y, to.Z, to.W, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, ParameterCoordinates = new[] { "from=ui_local", "to=ui_local" })]
    public void PlayPosition(Vector2 from, Vector2 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_POSITION, Options(easing, loop, pingPong), [from.X, from.Y, to.X, to.Y, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=dimensionless", "to=dimensionless", "duration=s" })]
    public void PlayScale(Vector2 from, Vector2 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_SCALE, Options(easing, loop, pingPong), [from.X, from.Y, to.X, to.Y, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "fromDegrees=degree", "toDegrees=degree", "duration=s" })]
    public void PlayRotation(float fromDegrees, float toDegrees, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_ROTATION, Options(easing, loop, pingPong), [fromDegrees, toDegrees, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=0_to_1", "to=0_to_1", "duration=s" })]
    public void PlayFill(float from, float to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_FILL, Options(easing, loop, pingPong), [from, to, duration]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, Summary = "Tweens an individual UIImage material override; the property declaration defines value units.")]
    public void PlayMaterialFloat(string property, float from, float to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_MATERIAL_FLOAT, Options(easing, loop, pingPong), [from, to, duration], [property]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "seconds=s" }, Summary = "Resets the common delay before calling a Play method.")]
    public void SetDelay(float seconds) => Invoke(UIAnimatorSelector.SET_DELAY, values: [seconds]);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopAll() => Invoke(UIAnimatorSelector.STOP_ALL);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void Stop(UITweenChannel channel) => Invoke(UIAnimatorSelector.STOP_CHANNEL, RuntimeComponentValue.EnumValue(channel));
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopColor() => Stop(UITweenChannel.COLOR);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopPosition() => Stop(UITweenChannel.POSITION);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopScale() => Stop(UITweenChannel.SCALE);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopRotation() => Stop(UITweenChannel.ROTATION);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopFill() => Stop(UITweenChannel.FILL);
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopMaterial() => Stop(UITweenChannel.MATERIAL);
    static int Options(UIEasing easing, bool loop, bool pingPong) => RuntimeComponentValue.EnumValue(easing) | (loop ? 4 : 0) | (pingPong ? 8 : 0);
}
