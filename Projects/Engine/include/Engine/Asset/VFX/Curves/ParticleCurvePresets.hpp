/// @file    ParticleCurvePresets.hpp
/// @brief   ParticleCurve の名前付きプリセット。Editor の UI と AI のオーサリング面で共有する。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note 「AAA に見えるか」を決めるのは色や粒子数より時間曲線の形。AI に生の (time, value) を
///       書かせても意図した形になる保証が無く失敗の切り分けもできないため、名前付き語彙にして
///       AI は "Spike" 等を選ぶだけで正しい形から始め、微調整だけを画像評価に任せる。Editor の
///       匿名 namespace ではなく Engine に置くのは、AI 側からも参照できる 1 定義にするため。
#pragma once

#include <Engine/Asset/VFX/Particles/ParticleEmitterSettings.hpp>
#include <cstdint>
#include <span>
#include <string_view>

namespace fbzz::asset {

/// 値は 0..1 の正規化で持ち、適用時に対象フィールドの最大値へ伸ばす。
/// @note 同じ「立ち上がって落ちる」形を size(0..1) と velocity(0..10) の双方へ使えるようにする。
struct ParticleCurvePreset {
    std::string_view name; ///< プリセット名。
    std::string_view description; ///< AI がプリセットを選ぶための意味説明
    renderer::ParticleCurveInterpolation interpolation; ///< キー間の補間方法。
    std::uint32_t keyCount; ///< 有効なキーの数。
    float keys[renderer::kMaxParticleCurveKeys][2]; ///< 時刻と正規化した値の組。
};

[[nodiscard]] inline std::span<const ParticleCurvePreset> ParticleCurvePresets()
{
    static constexpr ParticleCurvePreset kPresets[] = {
        { "Ramp Up", "Rises linearly from 0 to the maximum.", renderer::ParticleCurveInterpolation::Linear,
          2, {{0,0},{1,1}} },
        { "Ramp Down", "Falls linearly from the maximum to 0.", renderer::ParticleCurveInterpolation::Linear,
          2, {{0,1},{1,0}} },
        { "Constant 1", "Always at the maximum. Use it to temporarily disable a curve.",
          renderer::ParticleCurveInterpolation::Linear, 2, {{0,1},{1,1}} },
        { "Ease In", "Starts slowly and accelerates. A motion with a wind-up.",
          renderer::ParticleCurveInterpolation::Linear, 4, {{0,0},{0.4f,0.08f},{0.75f,0.42f},{1,1}} },
        { "Ease Out", "Starts fast and decelerates. The basic shape for landings and decay.",
          renderer::ParticleCurveInterpolation::Linear, 4, {{0,0},{0.25f,0.58f},{0.6f,0.92f},{1,1}} },
        { "Ease In-Out", "Zero speed at both ends. Does not look like a mechanical polyline.",
          renderer::ParticleCurveInterpolation::Smooth, 2, {{0,0},{1,1}} },
        { "Spike", "Rises instantly, drops quickly, and leaves a lingering tail. Explosion flashes and hit flashes.",
          renderer::ParticleCurveInterpolation::Linear, 4, {{0,0},{0.06f,1},{0.35f,0.22f},{1,0}} },
        { "Breathe", "A slow breathing pulse. The loop end equals the start so the seam does not jump. Flame light intensity.",
          renderer::ParticleCurveInterpolation::Smooth, 4,
          {{0,0.75f},{0.35f,1},{0.7f,0.62f},{1,0.75f}} },
        { "Blink", "Blinking with no intermediate values (Step interpolation). Warning lights and flickering magic circles.",
          renderer::ParticleCurveInterpolation::Step, 4, {{0,1},{0.25f,0},{0.5f,1},{0.75f,0}} },
        { "Grow And Settle", "Overshoots, then settles back slightly. Shockwaves and expanding shells.",
          renderer::ParticleCurveInterpolation::Smooth, 4, {{0,0},{0.3f,1},{0.55f,0.82f},{1,0.9f}} },
        { "Late Fade", "Holds until late, then vanishes at once. The last moments of smoke.",
          renderer::ParticleCurveInterpolation::Smooth, 4, {{0,1},{0.6f,0.92f},{0.85f,0.45f},{1,0}} },
    };
    return kPresets;
}

/// maxValue: 対象フィールドの実用上限 (size カーブなら 1.0、velocity なら 10.0 など)。
inline void ApplyParticleCurvePreset(renderer::ParticleCurve& curve,
                                     const ParticleCurvePreset& preset,
                                     float maxValue)
{
    const std::uint32_t count = preset.keyCount < 2 ? 2u
        : (preset.keyCount > renderer::kMaxParticleCurveKeys ? renderer::kMaxParticleCurveKeys
                                                          : preset.keyCount);
    curve.keyCount = count;
    for (std::uint32_t index = 0; index < count; ++index) {
        curve.keys[index].time  = preset.keys[index][0];
        curve.keys[index].value = preset.keys[index][1] * maxValue;
    }
    curve.interpolation = preset.interpolation;
}

} // namespace fbzz::asset
