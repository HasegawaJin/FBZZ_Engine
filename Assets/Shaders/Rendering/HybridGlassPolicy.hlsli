/// @file    HybridGlassPolicy.hlsli
/// @brief   型付きの Hybrid 受光マーカー、反射結果の種別、リゾルブ段階。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#ifndef FBZZ_HYBRID_GLASS_POLICY_HLSLI
#define FBZZ_HYBRID_GLASS_POLICY_HLSLI

static const float HYBRID_REFLECTION_RESOLVE_FINAL = 1.0f;
static const float HYBRID_REFLECTION_RESOLVE_SOURCE = 2.0f;
static const float HYBRID_REFLECTION_OPAQUE_SPECULAR = 1.0f;
static const float HYBRID_REFLECTION_DIELECTRIC_FULL = 2.0f;
static const float HYBRID_GLASS_SUPPORTED = 1.0f;
/// @note Marker2 は、オーサリングされていても未対応の透過も表す。どちらのマーカーも、不透明な SSR の元画像として標本化してはならない。
bool HybridGlassReceiver(float marker) { return isfinite(marker) && marker > 0.5f; }
/// @note Target2 のアルファは、整数部に Hybrid のマーカーを、下位 1/4 に反転したマテリアル AO を持つ。
/// @note 既存の 0 / 1 / 2 のマーカーは、AO が全面 (1) として復号され、反射の分類でも有効なまま。
float PackGBufferSurface(float marker, float materialAO) { return marker + 0.25f * (1.0f - saturate(materialAO)); }
float GBufferSurfaceMarker(float packedSurface) { return floor(packedSurface); }
float GBufferMaterialAO(float packedSurface) { return saturate(1.0f - 4.0f * frac(packedSurface)); }

bool HybridReflectionResolveActive(float stage)
{
    return stage == HYBRID_REFLECTION_RESOLVE_FINAL || stage == HYBRID_REFLECTION_RESOLVE_SOURCE;
}

#endif /// @note FBZZ_HYBRID_GLASS_POLICY_HLSLI
