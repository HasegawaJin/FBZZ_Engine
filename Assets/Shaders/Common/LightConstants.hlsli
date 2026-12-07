/// @file    LightConstants.hlsli
/// @brief   LightConstants (b3) cbuffer と点光源・スポット光源の構造体の単一定義。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 以前は Constants.hlsli / Terrain / Water が全文を、Decal が先頭 3 枠だけを手書きしていた。
/// @note Terrain は skyDimmer の枠を float2 _lightPad2 と書き、片方の更新に追従できていなかった。
/// @note Constants.hlsli を include できない Terrain / Decal / Water のために、定義をここへ集める。
/// @note レイアウトは Graphics/Renderer/View/Lighting/LightSystem.hpp の LightConstantsCB と完全に一致させる (576 bytes)。
#ifndef LIGHT_CONSTANTS_HLSLI
#define LIGHT_CONSTANTS_HLSLI

#include "Common/Binding.hlsli"

/// @note C++ の LightConstantsCB の配列長と一致させること。
/// @note PunctualShadowConstants.hlsli の FBZZ_LEGACY_SPOT_SLOT_BASE は MAX_POINT_LIGHTS と同じ値にする。
#define MAX_POINT_LIGHTS 8
#define MAX_SPOT_LIGHTS  4

struct PointLightData
{
    float3 position;
    float  range;
    float3 color;
    float  intensity;
};

struct SpotLightData
{
    float3 position;
    float  range;
    float3 direction;
    float  innerCos;
    float3 color;
    float  outerCos;
    float  intensity;
    float3 _pad;
};

cbuffer LightConstants : register(CB_LIGHT)
{
    float3 lightDir;
    float  _lightPad;
    float3 lightColor;
    float  lightIntensity;
    PointLightData pointLights[MAX_POINT_LIGHTS];
    SpotLightData  spotLights[MAX_SPOT_LIGHTS];
    int   pointLightCount;
    int   spotLightCount;
    /// @note 空・雲・光芒の昼夜減光係数。DirectionalLight の lightIntensity とは独立した軸。
    /// @note 以前は空系シェーダーが lightIntensity をそのまま減光に使っていたため、
    /// @note 太陽を明るくすると空まで白飛びして両者を別々に詰められなかった。
    /// @note CB レイアウトを変えずに済むよう、未使用だった _lightPad2 の 1 枠を充てている。
    float  skyDimmer;
    float  _lightPad2;
    float3 ambientColor;
    float  _ambientPad;
};

#endif /// @note LIGHT_CONSTANTS_HLSLI
