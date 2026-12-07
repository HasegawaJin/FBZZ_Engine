/// @file    HybridQualityToml.cpp
/// @brief   Hybrid 描画の品質設定の Reflect 宣言と、TOML テーブルとの読み書き。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "HybridQualityToml.hpp"
#include <Core/Logger/Logger.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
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
    util::BoundedUnsignedField(reflector, "reflectionSamples", quality.reflectionSamples, 1, 64);
    util::BoundedUnsignedField(reflector, "reflectionResolutionDivisor", quality.reflectionResolutionDivisor, 1, 2);
    reflector.Field("glassStochastic", quality.glassStochastic);
    util::BoundedUnsignedField(reflector, "historyLimit", quality.historyLimit, 1, 64);
    util::BoundedUnsignedField(reflector, "spatialRadius", quality.spatialRadius, 0, 2);
    util::BoundedUnsignedField(reflector, "glassBoundaryLimit", quality.glassBoundaryLimit, 1, 16);
    reflector.Field("maxTraceDistance", quality.maxTraceDistance);
    util::BoundedUnsignedField(reflector, "maxHistoryMiB", quality.maxHistoryMiB, 1, 16384);
    util::BoundedUnsignedField(reflector, "maxProbeCapturesPerFrame", quality.maxProbeCapturesPerFrame, 0, 16);
    reflector.Field("frameBudgetMs", quality.frameBudgetMs);
    reflector.Field("asUpdateBudgetMs", quality.asUpdateBudgetMs);
    reflector.Field("traceBudgetMs", quality.traceBudgetMs);
    reflector.Field("reconstructionBudgetMs", quality.reconstructionBudgetMs);
    reflector.Field("probeUpdateBudgetMs", quality.probeUpdateBudgetMs);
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
