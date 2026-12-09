/// @file    EnvironmentLightComponent.hpp
/// @brief   シーン全体の IBL (Image-Based Lighting) 設定を GameObject として管理するコンポーネント。
/// @author  Hasegawa Jin
/// @date    2026-06-23
/// @note ProjectSettings の ibl はグローバル設定。RenderSystem は最初のアクティブな本コンポーネントを
/// @note 採用して上書きし、シーンごとに異なる環境光を使い分けられるようにする。
#pragma once
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <cstdint>
#include <string>

namespace fbzz::scene {

/// @brief グローバル IBL の入力ソースを表す。
/// @note 既定 StaticDDS は後方互換。source キーを持たない既存シーンは従来通り .dds を読み込む。
enum class IblSource : uint8_t {
    StaticDDS  = 0,  ///< @note irradiancePath / prefilterPath の .dds をロード。
    DynamicSky = 1,  ///< @note 空キューブマップを実行時に焼いて畳み込む。
};

/// @note シーンの最初の有効な環境光を採用する。
struct EnvironmentLightComponent {
    bool        enabled       = true; ///< 環境光を使うか。
    IblSource   source        = IblSource::StaticDDS; ///< DynamicSky は RenderSystem の空連動ベイク経路を使う。
    std::string irradiancePath; ///< 拡散 IBL cube、StaticDDS のみ。
    std::string prefilterPath; ///< 鏡面畳み込み IBL cube、StaticDDS のみ。
    float       intensity     = 1.0f; ///< 環境光全体の強さの倍率。
    float       diffuseScale  = 1.0f; ///< 拡散成分に掛かる倍率。
    float       specularScale = 1.0f; ///< 鏡面成分に掛かる倍率。
    int         maxMipLevel   = 4; ///< prefilter の最大 mip インデックス。
    std::string rawEnvironmentPath; ///< Ray transport の未畳み込み線形 HDR DDS cube。irradiance/prefilter を代用しない。
    float rotationY = 0.0f; ///< Raw cube の右手系 Y 回転 [deg]。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "EnvironmentLight"; }

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled",        enabled);

        // enum は IReflector が直接扱わないため int 経由で反映する。
        // 範囲外値は StaticDDS にクランプして後方互換を保つ。
        static constexpr const char* kSourceLabels[] = { "StaticDDS", "DynamicSky" };
        int sourceValue = static_cast<int>(source);
        r.Enum("source", sourceValue, kSourceLabels);
        sourceValue = (sourceValue < 0 || sourceValue > 1) ? 0 : sourceValue;
        source = static_cast<IblSource>(sourceValue);

        r.Field("irradiancePath", irradiancePath);
        r.Field("prefilterPath",  prefilterPath);
        // 強度の節だけは宣言から描く。ソースと立方体マップのパスは並びの都合で Inspector が自分で描く。
        r.Section("Intensity");
        SpecField(r, "intensity", intensity, FieldSpec{}.Label("Overall Intensity").Step(0.01f).Range(0.0f, 10.0f));
        SpecField(r, "diffuseScale", diffuseScale, FieldSpec{}.Label("Diffuse Scale").Step(0.01f).Range(0.0f, 4.0f));
        SpecField(r, "specularScale", specularScale, FieldSpec{}.Label("Specular Scale").Step(0.01f).Range(0.0f, 4.0f));
        SpecField(r, "maxMipLevel", maxMipLevel,
                  FieldSpec{}.Label("Max Mip Level").Slider(1.0f, 8.0f).Format("%d (bake mips - 1)"));
        r.Field("rawEnvironmentPath", rawEnvironmentPath);
        r.Field("rotationY", rotationY);
    }
};

}
