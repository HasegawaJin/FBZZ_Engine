/// @file    ProceduralVFXTextures.hpp
/// @brief   VFX向けFlipbookテクスチャのCPUプロシージャル生成API。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once
#include <Engine/Api.hpp>

#include <cstdint>
#include <string>

namespace fbzz::asset {

/// @note Particle.hlsl が通常RGBAとして読めるFlipbookプリセット。
/// @note DistortionだけはRGを符号付き変位、Aを効果範囲として生成する。
enum class ProceduralFlipbookPreset : std::uint8_t {
    Smoke = 0,
    Fire,
    Explosion,
    Distortion,
};

/// @note 1行を1本のアニメーションとして生成する。
/// @note ParticleFlipbookSettings::spriteRandomRow と一致させ、行ごとに見た目の異なる粒子を選べるようにする。
struct ProceduralFlipbookSettings {
    ProceduralFlipbookPreset preset = ProceduralFlipbookPreset::Smoke; ///< 生成する絵の種類。
    int frameSize = 128; ///< 1 コマの 1 辺 [px]。
    int columns = 8; ///< アトラスの列数。
    int rows = 2; ///< アトラスの行数。1 行が 1 本のアニメーションになる。
    std::uint32_t seed = 1; ///< 乱数のシード。同じ値なら同じ絵になる。
    float noiseScale = 4.0f; ///< ノイズの空間周波数の倍率。
    float warpStrength = 0.65f; ///< ノイズによる歪みの強さ。
};

/// @note 生成結果は実ファイルパスを返す。Editor側でAssets起点パスへ正規化してアセットへ保存する。
struct ProceduralVFXTextureResult {
    bool success = false; ///< 生成に成功したか。
    std::string message; ///< 失敗の理由、または成功時の要約。
    std::string albedoPath; ///< 書き出した PNG の実ファイルパス。
};

/// @note outputDirectoryへ衝突しない連番名でPNGを書き出す。
[[nodiscard]] FBZZ_ENGINE_API ProceduralVFXTextureResult GenerateProceduralFlipbook(
    const std::string& outputDirectory, const ProceduralFlipbookSettings& inputSettings);

[[nodiscard]] FBZZ_ENGINE_API const char* ProceduralFlipbookPresetName(ProceduralFlipbookPreset preset);

} // namespace fbzz::asset
