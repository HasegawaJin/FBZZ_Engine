/// @file    FluidFireRendering.hpp
/// @brief   Fluid Fire の色 LUT、放射量、ソフトニーを共有する。
/// @author  Hasegawa Jin
/// @date    2026-09-24
#pragma once

#include <Engine/Asset/VFX/Particles/ParticleColorSpace.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace fbzz::asset {

/// 黒体色 LUT のサンプル数。
inline constexpr std::size_t kFluidFireColorLutSamples = 256;

/// @brief ParticleBlackbodyChroma と同じ色を 2D と HLSL で補間する LUT。
class FluidFireColorLut {
public:
    /// @brief 最大温度 1 K の LUT を作る。Reset を呼ぶまで色度は 0 のまま。
    FluidFireColorLut() = default;

    /// @brief 最大温度を指定して色度を計算する。
    /// @param[in] maxKelvin LUT の最終サンプルに対応する温度 [K]。1 未満は 1 に丸める。
    explicit FluidFireColorLut(float maxKelvin)
    {
        Reset(maxKelvin);
    }

    /// @brief 0 K から maxKelvin までを等間隔に並べ、各温度の黒体色度を再計算する。
    /// @param[in] maxKelvin LUT の最終サンプルに対応する温度 [K]。1 未満は 1 に丸める。
    void Reset(float maxKelvin)
    {
        m_maxKelvin = (std::max)(maxKelvin, 1.0f);
        for (std::size_t i = 0; i < m_chroma.size(); ++i) {
            const float kelvin = m_maxKelvin * static_cast<float>(i)
                / static_cast<float>(m_chroma.size() - 1);
            m_chroma[i] = scene::ParticleBlackbodyChroma(kelvin);
        }
    }

    /// @brief 温度に対応する黒体色度を、隣り合う 2 サンプルの線形補間で返す。
    /// @param[in] kelvin 温度 [K]。0 から最大温度の範囲へ丸める。
    /// @return 補間した発光 RGB 色度。
    [[nodiscard]] math::Vector3 Chroma(float kelvin) const
    {
        const float position = std::clamp(kelvin / m_maxKelvin, 0.0f, 1.0f)
            * static_cast<float>(m_chroma.size() - 1);
        const std::size_t index = (std::min)(static_cast<std::size_t>(position), m_chroma.size() - 2);
        const float t = position - static_cast<float>(index);
        const math::Vector3& a = m_chroma[index];
        const math::Vector3& b = m_chroma[index + 1];
        return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
    }

    /// @brief GPU へ転送するための生サンプル列を返す。
    /// @return 温度の昇順に並んだ色度。
    [[nodiscard]] const std::array<math::Vector3, kFluidFireColorLutSamples>& Samples() const noexcept
    {
        return m_chroma;
    }

    /// @brief 最終サンプルに対応する温度を返す。
    /// @return 最大温度 [K]。
    [[nodiscard]] float MaxKelvin() const noexcept
    {
        return m_maxKelvin;
    }

private:
    float m_maxKelvin = 1.0f; ///< 黒体色参照表の最終サンプルに対応する温度 [K]。
    std::array<math::Vector3, kFluidFireColorLutSamples> m_chroma{}; ///< 温度サンプル順に格納した黒体の発光 RGB 色度。
};

/// @brief 2D Fire と VolumeRaymarch.hlsl が使う黒体放射密度 q(T)。
/// @see https://developer.nvidia.com/gpugems/gpugems3/part-v-physics-simulation/chapter-30-real-time-simulation-and-rendering-3d-fluids GPU Gems 3, §30.3.1 Fire.
[[nodiscard]] inline math::Vector3 FluidFireBlackbodyRadiance(float temperature, float intensity,
                                                              const math::Vector3& chroma)
{
    const float t = (std::max)(temperature, 0.0f);
    const float radiance = t * t * t * t * (std::max)(intensity, 0.0f);
    return chroma * radiance;
}

/// @brief Ramp Fire は Ramp が色と放射量を決めるため温度の 4 乗を掛けない。
[[nodiscard]] inline math::Vector3 FluidFireRampRadiance(const math::Vector3& rampColor, float intensity)
{
    return rampColor * (std::max)(intensity, 0.0f);
}

/// @brief 2D Fire と 3D の積分後に同じ 1 − exp(−q) を適用する。
[[nodiscard]] inline math::Vector3 FluidFireSoftKnee(const math::Vector3& radiance)
{
    return { 1.0f - std::exp(-(std::max)(radiance.x, 0.0f)),
             1.0f - std::exp(-(std::max)(radiance.y, 0.0f)),
             1.0f - std::exp(-(std::max)(radiance.z, 0.0f)) };
}

}
