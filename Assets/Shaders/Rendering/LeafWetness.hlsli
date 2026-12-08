/// @file    LeafWetness.hlsli
/// @brief   葉と針葉の表面に、材質で制御する濡れた反射を足す。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#ifndef FBZZ_LEAF_WETNESS_HLSLI
#define FBZZ_LEAF_WETNESS_HLSLI

/// @note PBR の tex7 は、RG に接空間の傾き、B に残った水、A に水滴のカバレッジを持つ。
/// @note 薄い葉は広いハイライトを保つ。水滴はより狭い反射を担い、溜まった水は無い。
WetSurface ApplyLeafWetness(float3 albedo, float roughness, float4 profile,
                            float3 tangent, inout float3 normal)
{
    const float film = saturate(weatherWetness) * saturate(profile.b);
    const float beads = saturate(profile.a);
    const float wetRoughness = lerp(0.66f, 0.39f, beads);
    WetSurface surface;
    surface.albedo = albedo * (1.0f - saturate(weatherDarkening) * film * 0.35f);
    surface.roughness = lerp(roughness, min(roughness, wetRoughness), film);

    const float3 projectedTangent = tangent - normal * dot(normal, tangent);
    const float tangentLengthSq = dot(projectedTangent, projectedTangent);
    if (tangentLengthSq > 1.0e-8f)
    {
        const float3 T = projectedTangent * rsqrt(tangentLengthSq);
        const float2 slopes = (profile.rg * 2.0f - 1.0f) * film;
        normal = normalize(normal + T * slopes.x + cross(normal, T) * slopes.y);
    }
    return surface;
}

#endif
