/// @file    HybridQualitySettings.hpp
/// @brief   Explicit Hybrid workload limits and non-binding frame budget targets.
/// @author  Hasegawa Jin
/// @date    2026-10-02
#pragma once
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <tuple>

namespace fbzz::renderer {

enum class HybridQualityPreset : uint8_t { CUSTOM, LOW, BALANCED, HIGH, PERFORMANCE };

/// @note Targets are not measurements or automatic quality changes. Shared preparation and overlapping queues must be reported separately.
/// @see Docs/design/RayTracing.md Frame budgets, independent effect quality and bounded approximation.
struct HybridQualitySettings {
    uint32_t reflectionSamples = 4;  ///< 反射 1 画素あたりのサンプル数。
    uint32_t historyLimit = 32;  ///< 時間方向の履歴を積むフレーム数の上限。
    uint32_t spatialRadius = 1;  ///< 空間フィルターの半径 [px]。
    uint32_t glassBoundaryLimit = 16;  ///< ガラスの境界を追跡する回数の上限。
    /// @note Rough opaque transport may use half extent; sharp reflection and dielectric overrides retain full-resolution samples.
    uint32_t reflectionResolutionDivisor = 1;
    /// @note Opt-in smooth Fresnel single-path estimator; unvisited branches are not validated and deterministic transport stays the default.
    bool glassStochastic = false;
    /// @note Zero retains unbounded scene-lighting reflection queries. A finite no-hit requests existing SSR/IBL fallback, not a confirmed environment miss.
    float maxTraceDistance = 0;
    /// @note Per-view reconstruction working set; exceeding it keeps current-frame RAW rendering without allocating oversized histories.
    uint32_t maxHistoryMiB = 512;
    /// @note Shared across views in one resource-manager frame. Zero freezes refresh, not the last valid lighting; uncaptured probes fall back to global IBL.
    uint32_t maxProbeCapturesPerFrame = 1;
    float frameBudgetMs = 1000.0f / 60.0f;  ///< 1 フレーム全体の GPU 時間の目標 [ms]。
    float asUpdateBudgetMs = 1;  ///< 加速構造の更新に割く GPU 時間の目標 [ms]。
    float traceBudgetMs = 3;  ///< レイトレースに割く GPU 時間の目標 [ms]。
    float reconstructionBudgetMs = 1;  ///< 再構築 (ノイズ除去) に割く GPU 時間の目標 [ms]。
    float probeUpdateBudgetMs = 1;  ///< プローブ更新に割く GPU 時間の目標 [ms]。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const HybridQualitySettings&) const = default;
};

/// @brief HybridQualitySettings の項目一覧。全項目をアセット (.fzdata) と ProjectSettings.toml の `[render.hybrid]` が同じキーで保存する。
/// @note 並びが Inspector の表示順と保存の呼び出し順になる。符号なし整数の範囲は IsHybridQualityValid の検査範囲と同じ値で、食い違いはテストが検出する。
inline constexpr auto HYBRID_QUALITY_FIELDS = std::tuple{
    AssetField("reflectionSamples", &HybridQualitySettings::reflectionSamples).Within(1, 64),
    AssetField("reflectionResolutionDivisor", &HybridQualitySettings::reflectionResolutionDivisor).Within(1, 2),
    AssetField("glassStochastic", &HybridQualitySettings::glassStochastic),
    AssetField("historyLimit", &HybridQualitySettings::historyLimit).Within(1, 64),
    AssetField("spatialRadius", &HybridQualitySettings::spatialRadius).Within(0, 2),
    AssetField("glassBoundaryLimit", &HybridQualitySettings::glassBoundaryLimit).Within(1, 16),
    AssetField("maxTraceDistance", &HybridQualitySettings::maxTraceDistance),
    AssetField("maxHistoryMiB", &HybridQualitySettings::maxHistoryMiB).Within(1, 16384),
    AssetField("maxProbeCapturesPerFrame", &HybridQualitySettings::maxProbeCapturesPerFrame).Within(0, 16),
    AssetField("frameBudgetMs", &HybridQualitySettings::frameBudgetMs),
    AssetField("asUpdateBudgetMs", &HybridQualitySettings::asUpdateBudgetMs),
    AssetField("traceBudgetMs", &HybridQualitySettings::traceBudgetMs),
    AssetField("reconstructionBudgetMs", &HybridQualitySettings::reconstructionBudgetMs),
    AssetField("probeUpdateBudgetMs", &HybridQualitySettings::probeUpdateBudgetMs),
};
static_assert(IsCompleteSettingFieldList<HybridQualitySettings>(HYBRID_QUALITY_FIELDS),
    "HybridQualitySettings にメンバーを足したら HYBRID_QUALITY_FIELDS へも 1 行足すこと。");

/// @brief HybridQualitySettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<HybridQualitySettings> = HYBRID_QUALITY_FIELDS;

/// @brief Hybrid 描画の設定が各処理の対応範囲に収まるか調べる。
/// @param[in] value 反射、再構築、プローブ更新と GPU 時間の予算。
/// @return すべての設定が有効なら true。
[[nodiscard]] inline bool IsHybridQualityValid(const HybridQualitySettings& value)
{
    if (value.reflectionSamples < 1 || value.reflectionSamples > 64) {
        return false;
    }
    if (value.historyLimit < 1 || value.historyLimit > 64 || value.spatialRadius > 2) {
        return false;
    }
    if (value.glassBoundaryLimit < 1 || value.glassBoundaryLimit > 16) {
        return false;
    }
    if (value.reflectionResolutionDivisor != 1 && value.reflectionResolutionDivisor != 2) {
        return false;
    }

    // 履歴のメモリ量、プローブ更新数、トレース距離の予算を確かめる。
    if (value.maxHistoryMiB < 1 || value.maxHistoryMiB > 16384 || value.maxProbeCapturesPerFrame > 16) {
        return false;
    }
    if (!std::isfinite(value.maxTraceDistance) || value.maxTraceDistance < 0) {
        return false;
    }

    // 全体と処理ごとの計測時間の目標を同じ範囲 [ms] に揃える。
    for (float target : {value.frameBudgetMs, value.asUpdateBudgetMs, value.traceBudgetMs,
        value.reconstructionBudgetMs, value.probeUpdateBudgetMs}) {
        if (!std::isfinite(target) || target <= 0 || target > 1000) {
            return false;
        }
    }
    return true;
}

/// @note Presets specify work, not FPS guarantees; selecting one never changes mode, SSR Volume settings or player render scale.
[[nodiscard]] inline HybridQualitySettings MakeHybridQualityPreset(HybridQualityPreset preset)
{
    HybridQualitySettings value;
    if (preset == HybridQualityPreset::LOW) {
        value.reflectionSamples = 1;
        value.historyLimit = 16;
        value.glassBoundaryLimit = 8;
        value.maxTraceDistance = 50;
        value.maxHistoryMiB = 256;
        value.traceBudgetMs = 1;
    } else if (preset == HybridQualityPreset::BALANCED) {
        value.reflectionSamples = 2;
        value.historyLimit = 24;
        value.glassBoundaryLimit = 12;
        value.maxTraceDistance = 100;
        value.traceBudgetMs = 2;
    } else if (preset == HybridQualityPreset::HIGH) {
        value.reflectionSamples = 8;
        value.spatialRadius = 2;
        value.traceBudgetMs = 5;
    } else if (preset == HybridQualityPreset::PERFORMANCE) {
        value.reflectionSamples = 1;
        value.reflectionResolutionDivisor = 2;
        value.glassStochastic = true;
        value.frameBudgetMs = 1000.0f / 120.0f;
        value.traceBudgetMs = 3;
    }
    return value;
}

[[nodiscard]] inline HybridQualityPreset DetectHybridQualityPreset(const HybridQualitySettings& value)
{
    for (auto preset : {HybridQualityPreset::LOW, HybridQualityPreset::BALANCED, HybridQualityPreset::HIGH,
        HybridQualityPreset::PERFORMANCE}) {
        if (value == MakeHybridQualityPreset(preset)) {
            return preset;
        }
    }
    return HybridQualityPreset::CUSTOM;
}

} // namespace fbzz::renderer
