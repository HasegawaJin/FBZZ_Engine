/// @file    ErrorMaterial.hlsl
/// @brief   ビルド時に埋め込む、通常・スキニング描画用のマゼンタ診断シェーダー。
/// @author  Hasegawa Jin
/// @date    2026-10-05

/// @note b0 (CameraConstants)・b1 (ObjectConstants)・b7 (SkinningConstants) は Common/Constants.hlsli の正本をそのまま使う。
/// @note 以前は先頭の一部だけを書き写していた。正本のレイアウトが変わっても、この診断シェーダーが追従する。
/// @note 使わない cbuffer は DXC が DXIL のリソースから落とす。
/// @note include を足したら Projects/Graphics/CMakeLists.txt の DEPENDS (errorShaderIncludes) にも足すこと。
/// @see Docs/design/render-fallbacks.md
#include "Common/Constants.hlsli"

struct VertexInput
{
    float3 position : POSITION;
#if FBZZ_ERROR_SKINNED
    uint4 boneIndices : BLENDINDICES;
    float4 boneWeights : BLENDWEIGHT;
#endif
};

float4 VSMain(VertexInput input) : SV_POSITION
{
    float4 position = float4(input.position, 1);
#if FBZZ_ERROR_SKINNED
    float4x4 skin = boneMatrices[input.boneIndices.x] * input.boneWeights.x
                 + boneMatrices[input.boneIndices.y] * input.boneWeights.y
                 + boneMatrices[input.boneIndices.z] * input.boneWeights.z
                 + boneMatrices[input.boneIndices.w] * input.boneWeights.w;
    position = mul(position, skin);
#endif
    return mul(mul(position, world), viewProjection);
}

float4 PSMain() : SV_Target0
{
    return float4(1, 0, 1, 1);
}
