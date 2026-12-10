/// @file    ParticleOverdrawStats.hpp
/// @brief   パーティクルの重なり枚数 (fill rate) を数値として取り出すための集計結果。
/// @author  Hasegawa Jin
/// @date    2026-08-12

/// @note 実コストは粒子数でなく fill rate で決まるが、数値で取る手段が無かった。閾値を持てない
/// @note ヒートマップの代わりに、RenderSettings::particles.overdrawReadback を立てたフレームだけ
/// @note GPU から読み戻して集計する (同期を伴うため常時計測はしない)。
#pragma once
#include <Graphics/Api.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace fbzz::renderer {

struct ParticleOverdrawStats {
    /// @note 一度も計測していない / 直近の計測に失敗した場合 false。
    bool valid = false;
    /// @note 計測したフレーム番号。古い値を最新と読み違えないための印。
    std::uint64_t frame = 0;
    /// @note 1 枚以上塗られた画素の割合 (0..1)。パーティクルの画面占有率。
    float coveredRatio = 0.0f;
    /// @note 塗られた画素だけの平均重なり枚数。背景を含めないので「濃さ」を直接表す。
    float meanLayers = 0.0f;
    /// @note 最大重なり枚数。局所的なホットスポットの検出用。
    float maxLayers = 0.0f;
    /// @note 5 枚以上重なった画素の割合。ここが数 % を超えると fill rate が支配的になる。
    float heavyRatio = 0.0f;
    /// @note 全画素あたりの平均重なり枚数 = 実質的な塗りつぶし倍率。
    /// @note 1.0 なら画面 1 枚分、4.0 なら画面 4 枚分を塗っている。
    float overdrawFactor = 0.0f;
};

/// @note 直近に計測した結果を返す。まだ計測していなければ valid = false。
[[nodiscard]] FBZZ_GRAPHICS_API const ParticleOverdrawStats& GetLastParticleOverdrawStats();

/// @brief 読み戻した計数 RT から、重なり枚数の統計を求める。純粋な計算で GPU には触れない。
/// @param[in] counts RGBA の行優先の画素列。R が画素に重なった粒子の枚数 (粒子が重なるたびに 1.0 加算)。
/// @param[in] width 画素列の横幅 [px]。
/// @param[in] height 画素列の縦幅 [px]。
/// @param[in] frame 統計に付ける計測フレーム番号。
/// @return 0.5 枚以上を「塗られた画素」、5 枚以上を「重い画素」として集計した結果。
/// 画素数が 0、または counts が width * height * 4 要素に満たなければ valid = false。
[[nodiscard]] FBZZ_GRAPHICS_API ParticleOverdrawStats ComputeParticleOverdrawStats(
    std::span<const float> counts, std::uint32_t width, std::uint32_t height, std::uint64_t frame);

/// @note 計測結果を書き込む。Particle Overdraw パスだけが呼ぶ (エンジン内部用)。
FBZZ_GRAPHICS_API void SetLastParticleOverdrawStats(const ParticleOverdrawStats& stats);

} // namespace fbzz::renderer
