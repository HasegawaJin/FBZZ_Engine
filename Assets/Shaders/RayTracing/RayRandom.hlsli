/// @file    RayRandom.hlsli
/// @brief   レイトレーシング系 Compute Shader が共有する整数ハッシュと (0,1) 乱数。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note Common/Random.hlsli の Hash (Wang hash) とは別の整数ハッシュ。同じ翻訳単位へ両方を入れると名前が衝突する。
/// @note RayPathTrace.cs.hlsl / RayReflection.cs.hlsl が共有する。
/// @see https://github.com/skeeto/hash-prospector Hash Prospector, lowbias32 (実体は Common/IntegerHash.hlsli)
#ifndef FBZZ_RAY_RANDOM_HLSLI
#define FBZZ_RAY_RANDOM_HLSLI

#include "Common/IntegerHash.hlsli"

/// @brief 32 ビット整数を撹拌する (lowbias32)。
uint Hash(uint value)
{
    return HashLowBias32(value);
}

/// @brief state を進めて開区間 (0,1) の一様乱数を返す。
float Random(inout uint state)
{
    state = Hash(state + 0x9e3779b9u);
    /// @note 23-bit midpoint は FP32 で厳密な開区間 (0,1)。24-bit の最大 midpoint は 1 へ丸められる。
    return ((state >> 9) + 0.5f) * (1.0f / 8388608.0f);
}

#endif ///< @note FBZZ_RAY_RANDOM_HLSLI
