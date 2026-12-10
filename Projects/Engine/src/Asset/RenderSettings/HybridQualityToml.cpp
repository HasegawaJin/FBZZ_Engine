/// @file    HybridQualityToml.cpp
/// @brief   Hybrid 描画の品質設定の Reflect 宣言と、TOML テーブルとの読み書き。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "HybridQualityToml.hpp"
#include <Core/Logger/Logger.hpp>
#include <Engine/Serialization/SettingFieldReflect.hpp>
#include <Engine/Serialization/TomlReflector.hpp>

namespace fbzz::asset {

void ReflectHybridQuality(scene::IReflector& reflector, renderer::HybridQualitySettings& quality)
{
    if (!reflector.IsFileSerializer()) {
        const int previousPreset = static_cast<int>(renderer::DetectHybridQualityPreset(quality));
        int preset = previousPreset;
        static constexpr const char* HYBRID_PRESETS[] = {"Custom", "Low", "Balanced", "High", "Performance"};
        reflector.Enum("hybridPreset", preset, HYBRID_PRESETS);
        if (preset != previousPreset && preset > 0 && preset <= 4) {
            quality = renderer::MakeHybridQualityPreset(static_cast<renderer::HybridQualityPreset>(preset));
        }
    }
    // 項目の並び・範囲・キーは HYBRID_QUALITY_FIELDS が 1 か所で決める。アセットと ProjectSettings の [render.hybrid] が同じ宣言を使う。
    util::ReflectSettingFields(reflector, quality, renderer::HYBRID_QUALITY_FIELDS, util::SettingFormat::Asset);
}

bool LoadHybridQuality(const toml::table& table, renderer::HybridQualitySettings& out)
{
    // 省略した設定は既定値のまま残し、読み込んだ値は検証に通るまでローカルで保持する。
    renderer::HybridQualitySettings value;
    util::TomlReadReflector reader(table);
    reader.SetRecordTypeMismatches(true);
    ReflectHybridQuality(reader, value);
    if (!reader.TypeMismatches().empty()) {
        for (const std::string& mismatch : reader.TypeMismatches()) {
            FBZZ_LOG_WARN("HybridQuality: %s", mismatch.c_str());
        }
        return false;
    }
    if (!renderer::IsHybridQualityValid(value)) {
        return false;
    }
    out = value;
    return true;
}

void SaveHybridQuality(const renderer::HybridQualitySettings& value, toml::table& out)
{
    renderer::HybridQualitySettings copy = value;
    util::TomlWriteReflector writer(out);
    ReflectHybridQuality(writer, copy);
}

} // namespace fbzz::asset
