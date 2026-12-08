/// @file    FluidSourceMask.hpp
/// @brief   テクスチャ発生源 (FluidSourceShape::Texture) の濃さマスク。画像を 256×256 の 1 チャンネルへ落として持つ
/// @author  Hasegawa Jin
/// @date    2026-09-12
/// @note 256×256 に揃え、GPU の 4×4 タイルアトラスと CPU で同じ標本を引く。縦横比は発生源の size.x / size.y が持つ。
/// @note 画像から中身を埋めるのは Engine の FluidSourceMaskLoader。Fluid は素のデータと引き方だけを持つ。
#pragma once
#include <Fluid/Api.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace fbzz::fluid {

struct FluidSource;

/// @brief マスク 1 枚の一辺のテクセル数。
inline constexpr int kFluidSourceMaskSize = 256;
/// @brief GPU のアトラスの横タイル数。縦も同じ数で、タイル総数 (= 16) は発生源の上限 kMaxFluidSources と一致する。
inline constexpr int kFluidSourceMaskAtlasColumns = 4;

/// @brief 画像から作った濃さのマスク (輝度 × α を [0,1] で持つ)。
struct FluidSourceMask {
    std::vector<float> values; ///< kFluidSourceMaskSize² 個。行は上から下、値は [0,1] = 輝度 × α。空なら読めていない。

    /// @brief values が kFluidSourceMaskSize² 個そろっていて、マスクとして引けるかを返す。
    [[nodiscard]] bool IsValid() const
    {
        return values.size() == static_cast<std::size_t>(kFluidSourceMaskSize) * kFluidSourceMaskSize;
    }
};

/// @brief u, v ∈ [0,1] (v は上が 0) を双線形で引く。範囲外は縁の値。
/// @param[in] mask 引くマスク。
/// @param[in] u 横方向の位置 [0,1]。
/// @param[in] v 縦方向の位置 [0,1]。上が 0。
/// @return 補間した濃さ [0,1]。無効なマスクは 1 を返し、画像が無くても板の形に湧く。
/// @note GPU と同じテクセル中心規約 x = u × size − 0.5 (y も同じ) を使い、添字は [0, size − 1] に丸める。u・v の非有限値は 0 として扱う。
[[nodiscard]] FBZZ_FLUID_API float SampleFluidSourceMask(const FluidSourceMask& mask, float u, float v);

/// @brief 発生源の texture 参照からマスクの中身を埋める差し込み口。
/// @note Fluid は画像とアセットデータベースを持たず、Engine の FluidSourceMaskLoader (Engine/src/Asset/Fluid/Import/FluidSourceMaskLoader.cpp) が起動時に読み手を挿す。
using FluidSourceMaskResolver = bool (*)(const std::string& texture, FluidSourceMask& out);

/// @brief 差し込み口を差し替える。nullptr で «誰も埋めない» へ戻す。
/// @param[in] resolver 差し込む読み手。nullptr なら誰も埋めない。
/// @warning スレッドセーフではない。挿すのは起動時の 1 回だけ。
FBZZ_FLUID_API void SetFluidSourceMaskResolver(FluidSourceMaskResolver resolver);

/// @brief 差し込まれた読み手でマスクを埋める。
/// @param[in] texture 発生源の texture 参照。
/// @param[out] out 埋めるマスク。
/// @return 読み手が居ない・texture が空・読めなかったときは false (out は空)。
/// @note 空のマスクは SampleFluidSourceMask が 1 を返すので、板の形にそのまま湧く。
[[nodiscard]] FBZZ_FLUID_API bool ResolveFluidSourceMask(const std::string& texture, FluidSourceMask& out);

/// @brief 発生源と同じ添字でマスクを解決する。
/// @param[in] sources マスクを引く発生源の配列。
/// @param[out] outMasks sources と同じ添字で並ぶマスク。
/// @note テクスチャ以外・参照なし・解決失敗は空のマスクとし、発生源の形へのフォールバックを保つ。
FBZZ_FLUID_API void ResolveFluidSourceMasks(const std::vector<FluidSource>& sources, std::vector<FluidSourceMask>& outMasks);

} // namespace fbzz::fluid
