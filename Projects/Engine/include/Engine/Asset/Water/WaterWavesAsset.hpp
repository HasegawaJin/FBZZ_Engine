/// @file    WaterWavesAsset.hpp
/// @brief   水面で共有する、決定的な Gerstner 波の設定。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Asset/Data/DataAsset.hpp>
#include <Fluid/Fields/GerstnerWaves.hpp>
#include <array>
#include <cstdint>

namespace fbzz::asset {

/// @brief シードで生成する基底波の設定を .fzdata に保存する。
/// @see Docs/design/water-waves.md 水面の波
class WaterWavesAsset final : public DataAsset {
public:
    static constexpr const char* TYPE_NAME = "WaterWavesAsset"; ///< DataAsset の型名。

    const char* GetTypeName() const override { return TYPE_NAME; }
    FBZZ_ENGINE_API void Reflect(scene::IReflector& reflector) override;

    int algorithmVersion = static_cast<int>(fluid::GERSTNER_WAVE_GENERATION_ALGORITHM_VERSION); ///< 波の生成アルゴリズムの版番号。
    int seed = 0x6D2B79F5; ///< 乱数のシード。同じ設定なら同じ波を生成する。
    int waveCount = 8; ///< 生成する波の本数。
    float minimumWavelength = 4.0f; ///< 波長の下限 [m]。
    float maximumWavelength = 48.0f; ///< 波長の上限 [m]。
    float minimumAmplitude = 0.08f; ///< 振幅の下限 [m]。
    float maximumAmplitude = 0.45f; ///< 振幅の上限 [m]。
    float directionCenterRadians = 0.0f; ///< 波の進行方向の中心 [rad]。
    float directionSpreadRadians = 0.8f; ///< 進行方向の広がり [rad]。
    float minimumSteepness = 0.15f; ///< 波の鋭さ (steepness) の下限。
    float maximumSteepness = 0.55f; ///< 波の鋭さ (steepness) の上限。
    float minimumPhaseOffsetRadians = 0.0f; ///< 位相オフセットの下限 [rad]。
    float maximumPhaseOffsetRadians = 6.2831853071795864769f; ///< 位相オフセットの上限 [rad]。
    float waveGrouping = 0.45f; ///< 波の群の深さ [0,1]。
    float waveSpread = 0.0f; ///< 方向の広がり [0,1]。0 で 1 波 1 方向。

    /// @brief アセットの設定から基底波を生成する。設定が無効な場合は出力を変更しない。
    /// @param[out] out 最大 16 本の基底波の出力先。
    /// @return アルゴリズムの版、数値の範囲、波の本数のいずれかが無効なら false。
    [[nodiscard]] FBZZ_ENGINE_API bool GenerateWaves(
        std::array<fluid::GerstnerWave, fluid::MAX_BASE_GERSTNER_WAVES>& out) const;

    /// @brief 反射で公開する編集値を、数式だけを扱う生成器の設定へ変換する。
    [[nodiscard]] FBZZ_ENGINE_API fluid::GerstnerWaveGenerationSettings GenerationSettings() const;
};

} // namespace fbzz::asset
