/// @file    SunMoonRenderer.hpp
/// @brief   太陽・月ディスクをスカイドームとは別パスで描画する設定コンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-07-01
#pragma once
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

/// @brief 太陽と月のディスクと星を描く設定。大気散乱は SkyRenderer が担う。
struct SunMoonRenderer {
    bool          enabled      = true; ///< 大気散乱 (SkyRenderer) と発光ディスクを分ける設計。空色・IBL・雲と太陽/月の責務を独立させる。
    bool          sunEnabled   = true; ///< 太陽のディスクを描くか。
    float         sunDiskIntensity = 20.0f; ///< 太陽ディスクの明るさ。空の大気散乱の明るさは SkyRenderer::skyScatterIntensity が別に持つ。
    bool          moonEnabled  = false; ///< 月を描くか。
    float         moonSize     = 1.0f; ///< 月の見かけの大きさの倍率。
    float         moonBrightness = 0.6f; ///< 月の明るさ。
    math::Vector3 moonColor    = { 0.85f, 0.9f, 1.0f }; ///< 月の色 (線形 RGB)。
    float         starBrightness = 0.0f; ///< 夜空の星の輝度倍率。0 は星を描かない。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Sun Moon Renderer"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        // 画面の並び (節・表示条件) は Inspector が Reflect の宣言順に描く。保存キーと順序は変えない。
        r.Section("Sun");
        SpecField(r, "sunEnabled", sunEnabled, FieldSpec{}.Label("Sun Enabled"));
        SpecField(r, "sunDiskIntensity", sunDiskIntensity,
            FieldSpec{}.Label("Sun Disk Intensity").Step(0.1f).Range(0.0f, 1000.0f).VisibleIf(sunEnabled)
                .Tip("Brightness of the sun disk. The brightness of the sky itself is\n"
                     "Sky Scatter Intensity of the Sky Renderer."));
        r.Section("Moon");
        SpecField(r, "moonEnabled", moonEnabled, FieldSpec{}.Label("Moon Enabled"));
        SpecField(r, "moonSize", moonSize,
            FieldSpec{}.Label("Moon Size").Step(0.01f).Range(0.0f, 10.0f).VisibleIf(moonEnabled));
        SpecField(r, "moonBrightness", moonBrightness,
            FieldSpec{}.Label("Moon Brightness").Step(0.01f).Range(0.0f, 10.0f).VisibleIf(moonEnabled));
        SpecField(r, "moonColor", moonColor,
            FieldSpec{}.Label("Moon Color").AsColor().VisibleIf(moonEnabled));
        // 星の輝度は Inspector に出していなかった。保存と AI バスだけが扱う。
        SpecField(r, "starBrightness", starBrightness, FieldSpec{}.VisibleIf(false));
    }
};

}
