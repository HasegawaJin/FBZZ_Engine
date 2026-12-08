/// @file    GrassCardFields.hlsli
/// @brief   共有 Fiber 材質レイアウトの後ろへ足す草カードの値。
/// @author  Hasegawa Jin
/// @date    2026-11-04
    float cardAlphaCutoff;
    float cardSway;
    float cardSwayHz;
    FBZZ_MATERIAL_TEX_ALBEDO
    float4 cardSpeciesWeights;
    float4 cardSpeciesHeight;
    float4 cardSpeciesWidth;
    float4 cardSpeciesSway;
    float4 cardSpeciesSwayHz;
    uint cardSpeciesAtlas;
