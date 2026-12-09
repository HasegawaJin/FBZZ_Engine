/// @file    SkyRenderer.hpp
/// @brief   大気散乱スカイドーム設定コンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-05-21
///
/// @note 太陽方向・散乱係数など、空描画に必要な値を Scene に保持する。
/// @note 描画順やシェーダー実体は RenderSystem / Renderer が扱う。
#pragma once
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

/// @brief 大気散乱で空を描く設定。Rayleigh・Mie 散乱と太陽・夜の明るさを持つ。
struct SkyRenderer {
    /// @brief Rayleigh 散乱係数 [m⁻¹]。波長ごとに異なり、空が青い理由となる。
    /// @note 既定値は地球の標準大気に基づく近似値。
    math::Vector3 rayleighScattering = { 5.8e-3f, 13.5e-3f, 33.1e-3f };
    float         mieScattering      = 21.0e-4f; ///< Mie 散乱係数 [m⁻¹]。波長によらず、太陽の周りのかすみを作る。
    float         skyScatterIntensity = 20.0f; ///< 大気散乱そのものの明るさ。太陽ディスクの明るさは SunMoonRenderer::sunDiskIntensity が別に持つ。
    float         planetRadius       = 6371.0f; ///< シェーダーは km 単位の半径を使う。地球以外のスケールでも空を調整できるよう Scene に保持する。
    float         atmosphereRadius   = 6471.0f; ///< 大気の外縁の半径 [km]。planetRadius との差が大気の厚み。
    /// @brief Henyey-Greenstein 位相関数の非対称パラメーター (0=等方散乱, 1=完全前方散乱)。
    /// @note 既定 0.76 は大気中のエアロゾルに典型的な値で、太陽周辺のグローを再現する。
    float         mieG               = 0.76f;
    bool          enabled            = true; ///< 空の描画を使うか。

    /// @name 昼夜カーブ
    /// @{
    /// @brief 太陽の向きは DirectionalLight の transform が唯一のソースで、dayNightEnabled が
    /// @note 有効な間はその太陽高度 [度] から夜/夕方/昼の3キーで色・強度だけを補間する。
    /// @note 高度0°(地平線)が夕方のキーなので、ライトを水平に向ければ夕方になる。
    /// @note ON の間 DirectionalLight の color/intensity はここが上書きする (向きは上書きしない)。
    /// @note 太陽/月ディスクの描画設定は本構造体でなく SunMoonRenderer が持つ。
    bool          dayNightEnabled = false;

    /// @brief 夕方のキー (高度 0°) から昼・夜へ抜けきるまでの角度 [度]。
    /// @note 昼側と夜側で別々に持つ理由: golden hour は地平線上わずか数度で終わるが、薄明は
    /// @note 地平線下十数度まで続く。対称な1本の帯だと夕焼けか薄明のどちらかが必ず潰れる。
    float         dayAltitude   = 12.0f; ///< この高度以上で完全な昼
    float         nightAltitude = 8.0f; ///< 地平線からこの角度だけ沈むと完全な夜
    /// @}

    math::Vector3 dayColor    = { 1.0f, 0.98f, 0.95f }; ///< 日中の太陽光色
    math::Vector3 sunsetColor = { 1.0f, 0.5f, 0.2f }; ///< 日の出/日没の暖色 (高度 0° でこの色ちょうど)
    math::Vector3 nightColor  = { 0.1f, 0.15f, 0.3f }; ///< 夜の薄明 (月光相当)

    /// @brief 地表ライティングの強さ。1.0 で「白い拡散面が albedo そのままの明るさ」
    /// @note (Lighting.hlsli の LIGHT_UNIT_SCALE)。
    /// @note 日中の既定 4.0 の根拠: 空の輝度は skyScatterIntensity (既定20) から SkyCapture →
    /// @note irradiance キューブマップ (DIFFUSE_RADIANCE_LIMIT=4 でクランプ) を経て環境光になる。
    /// @note 低すぎると太陽の直接光がこの環境光に埋もれる。
    float         dayIntensity    = 4.0f;
    float         sunsetIntensity = 2.0f; ///< 夕方の太陽光の明るさ。
    float         nightIntensity  = 0.3f; ///< 夜の月光の明るさ。

    /// @name 空の見た目の明るさ (地表ライティングとは独立)
    /// @{
    /// @note ground lighting と別軸に分離し、LightConstants.skyDimmer 経由で Skydome / SunMoon /
    /// @note VolumetricCloud / VolumetricLight / エアリアルパースへ渡す。
    float         skyDayBrightness    = 1.5f;
    float         skySunsetBrightness = 1.0f; ///< 夕方の空の明るさ。
    float         skyNightBrightness  = 0.1f; ///< 夜の空の明るさ。
    /// @}

    /// @name 雲シャドウ (Phase C: CloudShadow)
    /// @{
    /// @note 雲密度を地表へ投影した「まだら影」を全 Lit シェーダーの影係数に乗算する。専用
    /// @note CloudShadowMap を焼かず、ワールド XZ で手続き型 FBM を評価する解析版 (低コスト・
    /// @note パス追加不要)。視認上の空の雲とは別系統で地表の光のゆらぎを演出する。
    float         cloudShadowStrength = 0.0f; ///< 0=無効。0.5〜0.8 で自然なまだら影
    float         cloudShadowCoverage = 0.5f; ///< 雲量 (大きいほど影が広い) [0,1]
    /// @brief 影のまだら1周期の大きさ [m]。シェーダーへ渡すときに逆数へ変換する。
    /// @note world→ノイズ UV スケールを直接公開すると 0.02 のような単位不明な値になるため。
    float         cloudShadowSize     = 50.0f;
    float         cloudShadowSpeed    = 1.0f; ///< 流れる速さ
    /// @}

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Sky Renderer"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // 画面の並び (節・補足・表示条件) は Inspector が Reflect の宣言順に描く。保存キーと順序は変えない。
        r.Section("Atmosphere");
        SpecField(r, "rayleighScattering", rayleighScattering,
            FieldSpec{}.Label("Rayleigh").Step(0.0001f).Range(0.0f, 1.0f));
        SpecField(r, "mieScattering", mieScattering,
            FieldSpec{}.Label("Mie Scattering").Step(0.0001f).Range(0.0f, 1.0f));
        SpecField(r, "skyScatterIntensity", skyScatterIntensity,
            FieldSpec{}.Label("Sky Scatter Intensity").Step(0.1f).Range(0.0f, 1000.0f)
                .Tip("Brightness of the atmospheric scattering itself. The brightness of the sun disk is\n"
                     "Sun Disk Intensity of the Sun Moon Renderer."));
        SpecField(r, "planetRadius", planetRadius,
            FieldSpec{}.Label("Planet Radius").Step(1.0f).Range(1.0f, 100000.0f));
        SpecField(r, "atmosphereRadius", atmosphereRadius,
            FieldSpec{}.Label("Atmosphere Radius").Step(1.0f).Range(1.0f, 100000.0f));
        SpecField(r, "mieG", mieG, FieldSpec{}.Label("Mie G").Gauge(-0.99f, 0.99f));

        r.Section("Day Night");
        SpecField(r, "dayNightEnabled", dayNightEnabled, FieldSpec{}.Label("Day Night Enabled"));
        if (dayNightEnabled) {
            // DayNight 有効時の Color / Intensity は空が上書きし、ライトは向きだけを指定する。
            r.Remark("The sun direction is the Transform of the Directional Light.\n"
                   "While enabled, this component decides that light's Color / Intensity.");
        }
        const bool dayNight = dayNightEnabled;
        SpecField(r, "dayAltitude", dayAltitude,
            FieldSpec{}.Label("Day Altitude").Step(0.5f).Range(0.1f, 90.0f).Decimals(1).Unit("\xc2\xb0")
                .VisibleIf(dayNight)
                .Tip("Once the sun rises to this altitude, it is full day.\n"
                     "The band from the horizon (0°) up to here is evening."));
        SpecField(r, "nightAltitude", nightAltitude,
            FieldSpec{}.Label("Night Altitude").Step(0.5f).Range(0.1f, 90.0f).Format("-%.1f\xc2\xb0")
                .VisibleIf(dayNight)
                .Tip("Once the sun sinks below the horizon by this angle, it is full night.\n"
                     "The band from the horizon (0°) down to here is twilight."));
        SpecField(r, "dayColor", dayColor, FieldSpec{}.Label("Day Color").AsColor().VisibleIf(dayNight));
        SpecField(r, "sunsetColor", sunsetColor,
            FieldSpec{}.Label("Sunset Color").AsColor().VisibleIf(dayNight)
                .Tip("Color when the sun altitude is exactly 0°.\n"
                     "To make an evening, point the Directional Light toward the horizon."));
        SpecField(r, "nightColor", nightColor, FieldSpec{}.Label("Night Color").AsColor().VisibleIf(dayNight));
        // Intensity=1 は白い拡散面が albedo の明るさになる単位 (LIGHT_UNIT_SCALE)。
        SpecField(r, "dayIntensity", dayIntensity,
            FieldSpec{}.Label("Day Intensity").Step(0.01f).Range(0.0f, 20.0f).VisibleIf(dayNight));
        SpecField(r, "sunsetIntensity", sunsetIntensity,
            FieldSpec{}.Label("Sunset Intensity").Step(0.01f).Range(0.0f, 20.0f).VisibleIf(dayNight));
        SpecField(r, "nightIntensity", nightIntensity,
            FieldSpec{}.Label("Night Intensity").Step(0.01f).Range(0.0f, 5.0f).VisibleIf(dayNight));
        // 空の倍率は地表への太陽光と独立し、Sky Scatter Intensity に乗算する。
        SpecField(r, "skyDayBrightness", skyDayBrightness,
            FieldSpec{}.Label("Sky Day Brightness").Step(0.01f).Range(0.0f, 20.0f).VisibleIf(dayNight));
        SpecField(r, "skySunsetBrightness", skySunsetBrightness,
            FieldSpec{}.Label("Sky Sunset Brightness").Step(0.01f).Range(0.0f, 20.0f).VisibleIf(dayNight));
        SpecField(r, "skyNightBrightness", skyNightBrightness,
            FieldSpec{}.Label("Sky Night Brightness").Step(0.01f).Range(0.0f, 5.0f).VisibleIf(dayNight));

        r.Section("Cloud Shadow");
        SpecField(r, "cloudShadowStrength", cloudShadowStrength,
            FieldSpec{}.Label("Cloud Shadow Strength").Gauge(0.0f, 1.0f));
        SpecField(r, "cloudShadowCoverage", cloudShadowCoverage,
            FieldSpec{}.Label("Cloud Shadow Coverage").Gauge(0.0f, 1.0f));
        // 中身は world→ノイズ UV スケールだが、Inspector では「まだら 1 周期の大きさ」で扱う。
        SpecField(r, "cloudShadowSize", cloudShadowSize,
            FieldSpec{}.Label("Cloud Shadow Size").Step(1.0f).Range(1.0f, 10000.0f).Decimals(0).Unit(" m"));
        SpecField(r, "cloudShadowSpeed", cloudShadowSpeed,
            FieldSpec{}.Label("Cloud Shadow Speed").Step(0.01f).Range(0.0f, 10.0f));
        if (cloudShadowSize < 1.0f) {
            cloudShadowSize = 1.0f;
        }
        // 0 度幅は補間が 0 除算になるため下限を持つ。
        if (dayAltitude   < 0.1f) {
            dayAltitude   = 0.1f;
        }
        if (nightAltitude < 0.1f) {
            nightAltitude = 0.1f;
        }
    }
};

}
