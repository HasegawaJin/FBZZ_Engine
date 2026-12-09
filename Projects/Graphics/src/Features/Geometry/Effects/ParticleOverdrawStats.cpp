/// @file    ParticleOverdrawStats.cpp
/// @brief   overdraw の統計計算と、直近の計測結果の保管。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note 計測は Particle Overdraw パスの内部で起きるが、読み手 (AI 連携・Editor の診断表示) は
/// @note レンダーパスの外にいる。パス側から戻り値で返す経路が無いため、「最後に測った 1 件」だけを
/// @note ここへ置く。フレーム番号を持たせて鮮度を判定できるようにしてある。
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawStats.hpp>
#include <algorithm>

namespace fbzz::renderer {
namespace {
/// 最後に計測した統計。読み手はレンダーパスの外にいるため、ここに 1 件だけ保存する (ファイル先頭の説明を参照)。
ParticleOverdrawStats g_lastStats;
} // namespace

ParticleOverdrawStats ComputeParticleOverdrawStats(
    std::span<const float> counts, std::uint32_t width, std::uint32_t height, std::uint64_t frame)
{
    // 重なり枚数の配列 (RGBA の画素が並ぶ) から、統計を計算する関数。
    // 被覆率 (粒子が 1 枚でも重なった画素の割合)、重なった画素の平均枚数、最大枚数、重い画素 (5 枚以上) の割合、画面全体の平均枚数 (overdrawFactor) を求める。
    if (width == 0 || height == 0) {
        return {};
    }
    constexpr std::size_t CHANNELS_PER_PIXEL = 4;
    const auto pixelCount = static_cast<std::size_t>(width) * height;
    if (counts.size() < pixelCount * CHANNELS_PER_PIXEL) {
        return {};
    }

    // 計数シェーダーは粒子が重なるたびに RGBA の R へ 1.0 を加える。
    // 枚数が 0.5 未満の画素は、粒子が重なっていないものとして数えない。5 枚以上の画素を、重い画素とする。
    constexpr float COVERED_LAYERS = 0.5f;
    constexpr float HEAVY_LAYERS = 5.0f;
    double layerSum = 0.0;
    std::size_t coveredCount = 0;
    std::size_t heavyCount = 0;
    float maxLayers = 0.0f;
    for (std::size_t index = 0; index < pixelCount; ++index) {
        const float layers = counts[index * CHANNELS_PER_PIXEL];
        if (layers < COVERED_LAYERS) {
            continue;
        }
        ++coveredCount;
        layerSum += layers;
        if (layers >= HEAVY_LAYERS) {
            ++heavyCount;
        }
        maxLayers = (std::max)(maxLayers, layers);
    }

    const auto pixels = static_cast<double>(pixelCount);
    ParticleOverdrawStats stats{};
    stats.valid = true;
    stats.frame = frame;
    stats.coveredRatio = static_cast<float>(static_cast<double>(coveredCount) / pixels);
    stats.meanLayers = coveredCount > 0
        ? static_cast<float>(layerSum / static_cast<double>(coveredCount)) : 0.0f;
    stats.maxLayers = maxLayers;
    stats.heavyRatio = static_cast<float>(static_cast<double>(heavyCount) / pixels);
    stats.overdrawFactor = static_cast<float>(layerSum / pixels);
    return stats;
}

const ParticleOverdrawStats& GetLastParticleOverdrawStats()
{
    // 最後に計測した統計を返す。
    return g_lastStats;
}

void SetLastParticleOverdrawStats(const ParticleOverdrawStats& stats)
{
    // 統計を保存する。
    g_lastStats = stats;
}

} // namespace fbzz::renderer
