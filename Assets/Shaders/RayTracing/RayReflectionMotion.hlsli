/// @file    RayReflectionMotion.hlsli
/// @brief   単一終端の反射と薄膜透過について、保守的な対応ガイドを作る。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#ifndef FBZZ_RAY_REFLECTION_MOTION_HLSLI
#define FBZZ_RAY_REFLECTION_MOTION_HLSLI

/// @note Kind1 は不透明な反射メッシュの終端。Kind2 は、既知の一定の反射環境を持つ、薄い透過メッシュの終端。
/// @note 変更されないシーン・コンテンツのキーは、終端のジオメトリとマテリアルが変わっていないことを証明する。実際の終端は、所有者・世代・プリミティブで特定する。
struct RayReflectionMotionGuide
{
    float4 terminalPositionParameter;
    uint4 objectPrimitiveKind;
};
struct RayReflectionSurface
{
    float4 positionDepth, normalRoughness, geometricNormalOffset;
    uint4 objectMaterialValid;
    RayReflectionMotionGuide motion;
};

/// @note これらの任意のガイドが表すのは、最初の界面の直接の分岐だけ。複数パスの総和で支配的な分岐は表さない。
struct RayReflectionGlassMotion
{
    RayReflectionMotionGuide reflected, transmitted;
    float3 reflectedRadiance, transmittedRadiance;
};

#endif /// @note FBZZ_RAY_REFLECTION_MOTION_HLSLI
