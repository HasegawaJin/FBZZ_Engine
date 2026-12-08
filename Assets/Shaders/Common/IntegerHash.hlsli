/// @file    IntegerHash.hlsli
/// @brief   32 ビット整数ハッシュ lowbias32 の単一定義。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 乱数 (RayTracing/RayRandom.hlsli)、粒子ノイズ (Rendering/ParticleNoise.hlsli)、多数ライトの標本抽出 (Rendering/ManyLightSampling.hlsli)、
/// @note クラスタライトカリング、水しぶきの発生判定が同じ撹拌を使う。複製すると片方の定数だけが変わって結果がずれるため、ここへ集約する。
/// @note Common/Random.hlsli の Hash (Wang hash) とは別のアルゴリズムで、出力も異なる。
/// @see https://github.com/skeeto/hash-prospector Hash Prospector, lowbias32 (定数 0x7feb352d / 0x846ca68b)
#ifndef INTEGER_HASH_HLSLI
#define INTEGER_HASH_HLSLI

/// @brief 32 ビット整数を撹拌して返す (lowbias32)。
uint HashLowBias32(uint value)
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    return value ^ (value >> 16u);
}

#endif ///< @note INTEGER_HASH_HLSLI
