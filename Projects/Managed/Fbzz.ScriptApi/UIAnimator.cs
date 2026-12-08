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

/// @brief UI アニメーションの加減速。LINEAR は等速、EASE_IN は加速、EASE_OUT は減速、EASE_IN_OUT は両端が緩やか。
public enum UIEasing { LINEAR = 0, EASE_IN = 1, EASE_OUT = 2, EASE_IN_OUT = 3 }

/// @brief 同時に独立して動かせるアニメーションの系統。系統ごとに Stop できる。
public enum UITweenChannel { COLOR = 0, POSITION = 1, SCALE = 2, ROTATION = 3, FILL = 4, MATERIAL = 5 }

/// @brief UI 要素の色・位置・拡縮・回転・塗り潰しを補間する UIAnimator の型付き facade。
public sealed class UIAnimator : NativeComponent
{
    internal UIAnimator(GameObject owner, ulong lifetimeToken = 0) : base(owner, (uint)NativeComponentKind.UI_ANIMATOR, lifetimeToken) { }
    /// @brief アニメーションを進めるか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query", Write = "live")]
    public bool Enabled { get => Invoke(UIAnimatorSelector.GET_ENABLED).Flag; set => Invoke(UIAnimatorSelector.SET_ENABLED, value ? 1 : 0); }
    /// @brief いずれかの系統が再生中か。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Read = "query")]
    public bool IsPlaying => Invoke(UIAnimatorSelector.GET_IS_PLAYING).Flag;
    /// @brief 色を補間する。
    /// @param from 開始の線形 RGBA。
    /// @param to 終了の線形 RGBA。
    /// @param duration かける時間 [s]。
    /// @param easing 加減速。
    /// @param loop 繰り返すか。
    /// @param pingPong 往復するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=linear_rgba", "to=linear_rgba", "duration=s" })]
    public void PlayColor(Vector4 from, Vector4 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_COLOR, Options(easing, loop, pingPong), [from.X, from.Y, from.Z, from.W, to.X, to.Y, to.Z, to.W, duration]);
    /// @brief 位置を補間する。
    /// @param from 開始位置。UI のローカル座標。
    /// @param to 終了位置。UI のローカル座標。
    /// @param duration かける時間 [s]。
    /// @param easing 加減速。
    /// @param loop 繰り返すか。
    /// @param pingPong 往復するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, ParameterCoordinates = new[] { "from=ui_local", "to=ui_local" })]
    public void PlayPosition(Vector2 from, Vector2 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_POSITION, Options(easing, loop, pingPong), [from.X, from.Y, to.X, to.Y, duration]);
    /// @brief 拡縮を補間する。
    /// @param from 開始の倍率 (無次元)。
    /// @param to 終了の倍率 (無次元)。
    /// @param duration かける時間 [s]。
    /// @param easing 加減速。
    /// @param loop 繰り返すか。
    /// @param pingPong 往復するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=dimensionless", "to=dimensionless", "duration=s" })]
    public void PlayScale(Vector2 from, Vector2 to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_SCALE, Options(easing, loop, pingPong), [from.X, from.Y, to.X, to.Y, duration]);
    /// @brief 回転を補間する。
    /// @param fromDegrees 開始角 [deg]。
    /// @param toDegrees 終了角 [deg]。
    /// @param duration かける時間 [s]。
    /// @param easing 加減速。
    /// @param loop 繰り返すか。
    /// @param pingPong 往復するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "fromDegrees=degree", "toDegrees=degree", "duration=s" })]
    public void PlayRotation(float fromDegrees, float toDegrees, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_ROTATION, Options(easing, loop, pingPong), [fromDegrees, toDegrees, duration]);
    /// @brief 塗り潰し量を補間する。
    /// @param from 開始の塗り潰し量 (0 〜 1)。
    /// @param to 終了の塗り潰し量 (0 〜 1)。
    /// @param duration かける時間 [s]。
    /// @param easing 加減速。
    /// @param loop 繰り返すか。
    /// @param pingPong 往復するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "from=0_to_1", "to=0_to_1", "duration=s" })]
    public void PlayFill(float from, float to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_FILL, Options(easing, loop, pingPong), [from, to, duration]);
    /// @brief UIImage の個別のマテリアル上書きの float を補間する。値の単位はそのプロパティの宣言に従う。
    /// @param property プロパティ名。
    /// @param from 開始値。
    /// @param to 終了値。
    /// @param duration かける時間 [s]。
    /// @param easing 加減速。
    /// @param loop 繰り返すか。
    /// @param pingPong 往復するか。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "duration=s" }, Summary = "Tweens an individual UIImage material override; the property declaration defines value units.")]
    public void PlayMaterialFloat(string property, float from, float to, float duration, UIEasing easing = UIEasing.LINEAR, bool loop = false, bool pingPong = false)
        => Invoke(UIAnimatorSelector.PLAY_MATERIAL_FLOAT, Options(easing, loop, pingPong), [from, to, duration], [property]);
    /// @brief 開始までの共通の遅延を設定する。Play 系を呼ぶ前に設定し直す。
    /// @param seconds 遅延 [s]。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live", ParameterUnits = new[] { "seconds=s" }, Summary = "Resets the common delay before calling a Play method.")]
    public void SetDelay(float seconds) => Invoke(UIAnimatorSelector.SET_DELAY, values: [seconds]);
    /// @brief すべての系統を止める。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopAll() => Invoke(UIAnimatorSelector.STOP_ALL);
    /// @brief 指定した系統を止める。
    /// @param channel 止める系統。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void Stop(UITweenChannel channel) => Invoke(UIAnimatorSelector.STOP_CHANNEL, RuntimeComponentValue.EnumValue(channel));
    /// @brief 色の補間を止める。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopColor() => Stop(UITweenChannel.COLOR);
    /// @brief 位置の補間を止める。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopPosition() => Stop(UITweenChannel.POSITION);
    /// @brief 拡縮の補間を止める。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopScale() => Stop(UITweenChannel.SCALE);
    /// @brief 回転の補間を止める。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopRotation() => Stop(UITweenChannel.ROTATION);
    /// @brief 塗り潰しの補間を止める。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopFill() => Stop(UITweenChannel.FILL);
    /// @brief マテリアル値の補間を止める。
    [ApiContract(RunModes = new[] { "Edit", "Play" }, Call = "live")]
    public void StopMaterial() => Stop(UITweenChannel.MATERIAL);
    static int Options(UIEasing easing, bool loop, bool pingPong) => RuntimeComponentValue.EnumValue(easing) | (loop ? 4 : 0) | (pingPong ? 8 : 0);
}
