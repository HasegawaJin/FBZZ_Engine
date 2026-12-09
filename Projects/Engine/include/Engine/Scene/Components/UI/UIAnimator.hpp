/// @file    UIAnimator.hpp
/// @brief   UIImage 向け Tween アニメーションコンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-05-23
///
/// @note 色と位置の変化を時間で補間し、UIAnimatorSystem が結果を書き込む。
/// @note UI 表示そのものは UISystem に委譲する。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdio>
#include <string>

namespace fbzz::scene {

enum class UIEasingType { Linear, EaseIn, EaseOut, EaseInOut };

/// @brief 色 (RGBA) を補間する設定と再生状態。
struct UIColorTween {
    math::Vector4 from     = { 1, 1, 1, 1 }; ///< 補間を開始するときの RGBA 色。
    math::Vector4 to       = { 1, 1, 1, 0 }; ///< 補間を終えるときの RGBA 色。
    float         duration = 1.0f; ///< 始点色から終点色への移行に掛ける時間 [秒]。
    float         elapsed  = 0.0f; ///< 色の補間を開始してからの経過時間 [秒]。
    UIEasingType  easing   = UIEasingType::Linear; ///< 経過時間から色の補間率を求めるイージング。
    bool          loop     = false; ///< 色の補間を終えたら次の周期を開始するかどうか。
    /// @brief ループごとに from/to を反転する。往復アニメーションに使う。
    /// @note loop との違い: loop は終端でリセット、pingPong は折り返す。
    bool          pingPong = false; ///< 色を繰り返し補間するときに始点と終点を交互に入れ替えるかどうか。
    bool          active   = false; ///< false のとき UIAnimatorSystem はこのトゥイーンをスキップする
};

/// @brief ローカル位置を補間する設定と再生状態。
struct UIPositionTween {
    math::Vector2 from     = { 0, 0 }; ///< 開始時に Transform へ書くローカル X、Y 座標。
    math::Vector2 to       = { 100, 0 }; ///< 終了時に Transform へ書くローカル X、Y 座標。
    float         duration = 1.0f; ///< 始点位置から終点位置への移行に掛ける時間 [秒]。
    float         elapsed  = 0.0f; ///< 位置の補間を開始してからの経過時間 [秒]。
    UIEasingType  easing   = UIEasingType::Linear; ///< 経過時間から位置の補間率を求めるイージング。
    bool          loop     = false; ///< 位置の補間を終えたら次の周期を開始するかどうか。
    bool          pingPong = false; ///< 位置の補間を繰り返すときに始点と終点を交互に入れ替えるかどうか。
    bool          active   = false; ///< 位置の補間を処理するかどうか。
};

/// @brief ローカルスケールを補間する設定と再生状態。
struct UIScaleTween {
    math::Vector2 from     = { 1, 1 }; ///< 開始時に設定するローカル X、Y スケール倍率。
    math::Vector2 to       = { 1.2f, 1.2f }; ///< 終了時に設定するローカル X、Y スケール倍率。
    float         duration = 0.3f; ///< 始点スケールから終点スケールへの移行に掛ける時間 [秒]。
    float         elapsed  = 0.0f; ///< スケールの補間を開始してからの経過時間 [秒]。
    UIEasingType  easing   = UIEasingType::EaseOut; ///< 経過時間からスケールの補間率を求めるイージング。
    bool          loop     = false; ///< スケールの補間を終えたら次の周期を開始するかどうか。
    bool          pingPong = false; ///< スケールの補間を繰り返すときに始点と終点を交互に入れ替えるかどうか。
    bool          active   = false; ///< スケールの補間を処理するかどうか。
};

/// @brief 1 つの数値を動かすトゥイーン。回転・塗り潰し量・マテリアルの 1 パラメータが使う。
/// @note 既存 3 種は Reflect でフィールド名を平坦に並べており (colorFrom / posFrom …)、1 つの
/// @note テンプレートへまとめるとシーンに保存済みのキー名が変わって既存シーンが壊れるため、
/// @note 型ごとに分けたまま数値版だけ追加している。
struct UIFloatTween {
    float        from     = 0.0f; ///< 開始時に対象プロパティへ書く値。単位はプロパティに従う。
    float        to       = 1.0f; ///< 終了時に対象プロパティへ書く値。単位はプロパティに従う。
    float        duration = 0.3f; ///< 始点値から終点値への移行に掛ける時間 [秒]。
    float        elapsed  = 0.0f; ///< 数値の補間を開始してからの経過時間 [秒]。
    UIEasingType easing   = UIEasingType::Linear; ///< 経過時間から数値の補間率を求めるイージング。
    bool         loop     = false; ///< 数値の補間を終えたら次の周期を開始するかどうか。
    bool         pingPong = false; ///< 数値の補間を繰り返すときに始点と終点を交互に入れ替えるかどうか。
    bool         active   = false; ///< 対象プロパティの数値補間を処理するかどうか。
};

/// @brief UI 要素の色・位置・スケール・回転・塗りつぶし・マテリアル値を時間で補間するコンポーネント。
struct UIAnimator {
    UIColorTween    colorTween; ///< UI の色に反映する補間設定と再生状態。
    UIPositionTween positionTween; ///< UI の位置に反映する補間設定と再生状態。
    UIScaleTween    scaleTween; ///< UI のスケールに反映する補間設定と再生状態。
    UIFloatTween    rotationTween; ///< 度。UIAnimatorSystem が transform.rotation の Z へ書く。
    UIFloatTween    fillTween; ///< UIImage.fillAmount [0,1]。クールダウンや充填の演出に使う。
    /// @brief UIImage の要素ごとマテリアル上書き 1 つ。materialParam が空なら何もしない。
    /// @note 複数を同時に動かしたい場面は .mat 側で 1 つの進行度から派生させたほうが破綻しない
    /// @note (色と縁と発光がばらばらに進むと調整が指数的に増える)。入口は 1 本に絞る。
    UIFloatTween    materialTween; ///< UIImage のマテリアルパラメーター 1 個へ反映する補間設定と再生状態。
    std::string     materialParam; ///< 補間値を書き込む UIImage のマテリアルパラメーター名。空なら書き込まない。

    /// @brief 再生開始までの待ち (秒)。全トゥイーン共通。
    /// @note 連結ではなく待ちにする理由: 「0.1 秒後に出る」のように絶対時刻で指定したい場面が
    /// @note 多い。待ちだけあれば、同時再生も段差も作れる。
    float           delay   = 0.0f; ///< コンポーネント内の補間を始めるまでの待機時間 [秒]。
    float           delayElapsed = 0.0f; ///< ランタイム専用: delay の消化量。

    bool            enabled = true; ///< このコンポーネントが保持するトゥイーンを更新するかどうか。

    /// @brief Tween 再生 API。ScriptProxy / Inspector ボタンの両方から同じ入口を使う。
    /// @note elapsed と active の初期化規則を呼び出し側へ分散させると、途中再生・ループ・
    /// @note pingPong の挙動が API ごとにずれるため、ここへ集約する。
    void PlayColor(const math::Vector4& from, const math::Vector4& to,
                   float duration, UIEasingType easing = UIEasingType::Linear,
                   bool loop = false, bool pingPong = false)
    {
        colorTween.from = from;
        colorTween.to = to;
        colorTween.duration = duration;
        colorTween.elapsed = 0.0f;
        colorTween.easing = easing;
        colorTween.loop = loop;
        colorTween.pingPong = pingPong;
        colorTween.active = true;
        enabled = true;
    }

    /// @brief 位置の補間を開始する。
    /// @param[in] from 開始時のローカル位置。
    /// @param[in] to 終了時のローカル位置。
    /// @param[in] duration 所要時間 [s]。
    /// @param[in] easing 補間の緩急。
    /// @param[in] loop true なら終了後に最初から繰り返す。
    /// @param[in] pingPong true なら終了後に往復する。
    void PlayPosition(const math::Vector2& from, const math::Vector2& to,
                      float duration, UIEasingType easing = UIEasingType::Linear,
                      bool loop = false, bool pingPong = false)
    {
        positionTween.from = from;
        positionTween.to = to;
        positionTween.duration = duration;
        positionTween.elapsed = 0.0f;
        positionTween.easing = easing;
        positionTween.loop = loop;
        positionTween.pingPong = pingPong;
        positionTween.active = true;
        enabled = true;
    }

    /// @brief スケールの補間を開始する。
    /// @param[in] from 開始時のローカルスケール倍率。
    /// @param[in] to 終了時のローカルスケール倍率。
    /// @param[in] duration 所要時間 [s]。
    /// @param[in] easing 補間の緩急。
    /// @param[in] loop true なら終了後に最初から繰り返す。
    /// @param[in] pingPong true なら終了後に往復する。
    void PlayScale(const math::Vector2& from, const math::Vector2& to,
                   float duration, UIEasingType easing = UIEasingType::Linear,
                   bool loop = false, bool pingPong = false)
    {
        scaleTween.from = from;
        scaleTween.to = to;
        scaleTween.duration = duration;
        scaleTween.elapsed = 0.0f;
        scaleTween.easing = easing;
        scaleTween.loop = loop;
        scaleTween.pingPong = pingPong;
        scaleTween.active = true;
        enabled = true;
    }

    /// @brief 数値トゥイーンの共通の起こし方。回転・塗り潰し・マテリアルが同じ規則で動く。
    static void StartFloat(UIFloatTween& tween, float from, float to, float duration,
                           UIEasingType easing, bool loop, bool pingPong)
    {
        tween.from     = from;
        tween.to       = to;
        tween.duration = duration;
        tween.elapsed  = 0.0f;
        tween.easing   = easing;
        tween.loop     = loop;
        tween.pingPong = pingPong;
        tween.active   = true;
    }

    /// @brief 回転の補間を開始する。
    /// @param[in] fromDegrees 開始時の回転角 [度]。
    /// @param[in] toDegrees 終了時の回転角 [度]。
    /// @param[in] duration 所要時間 [s]。
    /// @param[in] easing 補間の緩急。
    /// @param[in] loop true なら終了後に最初から繰り返す。
    /// @param[in] pingPong true なら終了後に往復する。
    void PlayRotation(float fromDegrees, float toDegrees, float duration,
                      UIEasingType easing = UIEasingType::Linear,
                      bool loop = false, bool pingPong = false)
    {
        StartFloat(rotationTween, fromDegrees, toDegrees, duration, easing, loop, pingPong);
        enabled = true;
    }

    /// @brief 塗りつぶし量の補間を開始する。
    /// @param[in] from 開始時の塗りつぶし量。
    /// @param[in] to 終了時の塗りつぶし量。
    /// @param[in] duration 所要時間 [s]。
    /// @param[in] easing 補間の緩急。
    /// @param[in] loop true なら終了後に最初から繰り返す。
    /// @param[in] pingPong true なら終了後に往復する。
    void PlayFill(float from, float to, float duration,
                  UIEasingType easing = UIEasingType::Linear,
                  bool loop = false, bool pingPong = false)
    {
        StartFloat(fillTween, from, to, duration, easing, loop, pingPong);
        enabled = true;
    }

    /// @brief マテリアルの float パラメーターの補間を開始する。
    /// @param[in] param 補間するパラメーター名。
    /// @param[in] from 開始時の値。
    /// @param[in] to 終了時の値。
    /// @param[in] duration 所要時間 [s]。
    /// @param[in] easing 補間の緩急。
    /// @param[in] loop true なら終了後に最初から繰り返す。
    /// @param[in] pingPong true なら終了後に往復する。
    void PlayMaterialFloat(const std::string& param, float from, float to, float duration,
                           UIEasingType easing = UIEasingType::Linear,
                           bool loop = false, bool pingPong = false)
    {
        materialParam = param;
        StartFloat(materialTween, from, to, duration, easing, loop, pingPong);
        enabled = true;
    }

    /// @brief 次に起こすトゥイーンの開始を遅らせる。Play* より先に呼ぶこと。
    void SetDelay(float seconds)
    {
        delay        = seconds;
        delayElapsed = 0.0f;
    }

    /// @brief 色の補間を止める。
    void StopColor() { colorTween.active = false; }
    /// @brief 位置の補間を止める。
    void StopPosition() { positionTween.active = false; }
    /// @brief スケールの補間を止める。
    void StopScale() { scaleTween.active = false; }
    /// @brief 回転の補間を止める。
    void StopRotation() { rotationTween.active = false; }
    /// @brief 塗りつぶし量の補間を止める。
    void StopFill() { fillTween.active = false; }
    /// @brief マテリアル値の補間を止める。
    void StopMaterial() { materialTween.active = false; }
    /// @brief すべての補間を止める。
    void StopAll()
    {
        StopColor();
        StopPosition();
        StopScale();
        StopRotation();
        StopFill();
        StopMaterial();
    }

    /// @brief 有効で、いずれかの補間が再生中か。
    bool IsPlaying() const
    {
        return enabled && (colorTween.active || positionTween.active || scaleTween.active
                        || rotationTween.active || fillTween.active || materialTween.active);
    }

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "UIAnimator"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // Inspector で編集する Tween パラメーター。
        static constexpr const char* kEasingLabels[] = { "Linear", "Ease In", "Ease Out", "Ease In Out" };

        r.Group("Color Tween");
        r.ColorField("colorFrom",        colorTween.from);
        r.ColorField("colorTo",          colorTween.to);
        r.FloatRange("colorDuration", colorTween.duration, 0.01f, 60.0f);
        int colorEasing = static_cast<int>(colorTween.easing);
        r.Enum("colorEasing", colorEasing, kEasingLabels);
        colorEasing = (colorEasing < 0 || colorEasing > 3) ? 0 : colorEasing;
        colorTween.easing = static_cast<UIEasingType>(colorEasing);
        r.Field("colorLoop",        colorTween.loop);
        r.Field("colorPingPong",    colorTween.pingPong);
        r.Field("colorActive",      colorTween.active);

        r.Group("Position Tween");
        r.Field("posFrom",          positionTween.from);
        r.Field("posTo",            positionTween.to);
        r.FloatRange("posDuration", positionTween.duration, 0.01f, 60.0f);
        int posEasing = static_cast<int>(positionTween.easing);
        r.Enum("posEasing", posEasing, kEasingLabels);
        posEasing = (posEasing < 0 || posEasing > 3) ? 0 : posEasing;
        positionTween.easing = static_cast<UIEasingType>(posEasing);
        r.Field("posLoop",          positionTween.loop);
        r.Field("posPingPong",      positionTween.pingPong);
        r.Field("posActive",        positionTween.active);

        r.Group("Scale Tween");
        r.Field("scaleFrom",        scaleTween.from);
        r.Field("scaleTo",          scaleTween.to);
        r.FloatRange("scaleDuration", scaleTween.duration, 0.01f, 60.0f);
        int scaleEasing = static_cast<int>(scaleTween.easing);
        r.Enum("scaleEasing", scaleEasing, kEasingLabels);
        scaleEasing = (scaleEasing < 0 || scaleEasing > 3) ? 0 : scaleEasing;
        scaleTween.easing = static_cast<UIEasingType>(scaleEasing);
        r.Field("scaleLoop",        scaleTween.loop);
        r.Field("scalePingPong",    scaleTween.pingPong);
        r.Field("scaleActive",      scaleTween.active);

        // 数値トゥイーン 3 種は項目の並びを上の 3 つと揃える。既存 3 種がフィールド名を
        // 平坦に並べているため、ここだけ入れ子にすると保存キーの付け方が 2 種類になる。
        const auto reflectFloatTween = [&](const char* prefix, UIFloatTween& tween,
                                           float minDuration, float maxDuration) {
            char key[48];
            const auto name = [&](const char* suffix) -> const char* {
                std::snprintf(key, sizeof(key), "%s%s", prefix, suffix);
                return key;
            };
            r.Field(name("From"), tween.from);
            r.Field(name("To"),   tween.to);
            r.FloatRange(name("Duration"), tween.duration, minDuration, maxDuration);
            int easing = static_cast<int>(tween.easing);
            r.Enum(name("Easing"), easing, kEasingLabels);
            easing = (easing < 0 || easing > 3) ? 0 : easing;
            tween.easing = static_cast<UIEasingType>(easing);
            r.Field(name("Loop"),     tween.loop);
            r.Field(name("PingPong"), tween.pingPong);
            r.Field(name("Active"),   tween.active);
        };

        r.Group("Rotation Tween");
        reflectFloatTween("rot", rotationTween, 0.01f, 60.0f);
        r.Tooltip("Degrees. Rotates only around the Z axis");

        r.Group("Fill Tween");
        reflectFloatTween("fill", fillTween, 0.01f, 60.0f);
        r.Tooltip("Animates UIImage.fillAmount on the same GameObject");

        r.Group("Material Tween");
        r.Field("materialParam", materialParam);
        r.Tooltip("Parameter name of the .mat to animate. Does nothing when empty."
                  "The value goes into a per-element override, so it does not affect other elements using the same .mat");
        reflectFloatTween("mat", materialTween, 0.01f, 60.0f);

        r.Group("Timing");
        r.FloatRange("delay", delay, 0.0f, 60.0f);
        r.Tooltip("Wait before playback starts (seconds). Shared by all tweens");
    }
};

}
