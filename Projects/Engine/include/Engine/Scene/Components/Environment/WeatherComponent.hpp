/// @file    WeatherComponent.hpp
/// @brief   シーン全体の天候 (降雨量と路面の濡れ) を持つコンポーネント
/// @author  Hasegawa Jin
/// @date    2026-08-25
///
/// @note EnvironmentLightComponent と同じ「シーンに 1 つ」パターン。
/// @note 複数ある場合は最初の有効な 1 つを使う。
#pragma once
#include <Engine/Reflection/Reflection.hpp>

namespace fbzz::scene {

/// @brief 雨・濡れ・風などの天候の設定を持つコンポーネント。
struct WeatherComponent {
    bool enabled = true; ///< 天候を使うか。

    float rainIntensity = 0.0f; ///< 降雨量 [0, 1]。雨パーティクルの発生量と、下の wetness の到達点を決める。

    /// @note rainIntensity から wetness を時間積分するか。
    /// @note 雨が降った «あと» に地面が濡れるのが天候で、雨脚と濡れが同じフレームで立ち上がると
    /// @note 書き割りに見える。手付けでカーブを作るときは切って wetness を直接書く。
    bool autoWetness = true;

    float wetDuration = 8.0f; ///< 乾いた状態から rainIntensity ぶんまで濡れるのに要する秒数。
    float dryDuration = 30.0f; ///< 雨が止んでから乾ききるまでの秒数。乾く方が遅いのが自然。

    float wetness = 0.0f; ///< 濡れ量 [0, 1]。autoWetness が有効な間は WeatherSystem が毎フレーム書く。

    float darkening = 0.55f; ///< 濡れによる albedo の減衰 [0, 1]。多孔質な表面が水を吸って暗くなる量。

    float puddleAmount = 0.6f; ///< 水平な面に水が溜まる量 [0, 1]。上向きの面ほど強く効く。

    /// @note rainIntensity = 1 のときの雨粒の発生量 [個/秒]。WeatherSystem がこの GameObject と
    /// @note その子の ParticleEmitter へ rainEmitRate * rainIntensity を毎フレーム書く。
    /// @note emitRate を倍率で触ると元の値の退避が要り、Play/Stop や DLL リロードを挟むと
    /// @note «だんだん弱くなる雨» になる。正本をここ 1 か所にすれば同じ値へ落ち着く。
    float rainEmitRate = 4000.0f;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Weather"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);

        r.Group("Rain");
        r.FloatRange("rainIntensity", rainIntensity, 0.0f, 1.0f);
        r.Tooltip("Rain amount. At 0 there is neither rain nor wetness.\n"
                  "Determines the emission amount of the Particle Emitters on this GameObject and its children");
        r.Field("rainEmitRate", rainEmitRate);
        r.Tooltip("Raindrop emission amount at rainIntensity = 1 [particles/s]");

        r.Group("Wetness");
        r.Field("autoWetness", autoWetness);
        r.Tooltip("Integrates wetness over time from rainIntensity.\n"
                  "Turn it off when authoring the curve by hand");
        r.Field("wetDuration", wetDuration);
        r.Field("dryDuration", dryDuration);
        r.FloatRange("wetness", wetness, 0.0f, 1.0f);
        r.Tooltip("Overwritten every frame while autoWetness is enabled");
        r.FloatRange("darkening", darkening, 0.0f, 1.0f);
        r.FloatRange("puddleAmount", puddleAmount, 0.0f, 1.0f);
    }
};

}
