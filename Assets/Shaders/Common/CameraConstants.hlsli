/// @file    CameraConstants.hlsli
/// @brief   CameraConstants (b0) cbuffer の単一定義。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 以前は Constants.hlsli / Terrain / Decal / Water が同じレイアウトを手書きしていた。
/// @note 末尾の 2 枠はパスごとに意味が違い、写しごとに名前も違ったため、どれが正しいのか
/// @note シェーダーを開くたびに突き合わせる必要があった。定義と枠の意味をここへ集約する。
/// @note Constants.hlsli は ObjectConstants (b1) も宣言するため、b1 を自前の構造体で使う
/// @note Terrain / Decal / Water は Constants.hlsli ではなくこのファイルを include する。
/// @note レイアウトは Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp の PerFrameCB と一致させる (288 bytes)。
/// @note Water は WaterRenderPass.cpp の WaterCameraCB が同じ 288 bytes を別の構造体で書き込む。
/// @note 先頭から同じ並びで、意味が分かれるのは末尾の 2 枠だけ。地形は PerFrameCB (MakeCameraFrameCB) をそのまま使う。
#ifndef CAMERA_CONSTANTS_HLSLI
#define CAMERA_CONSTANTS_HLSLI

#include "Common/Binding.hlsli"

cbuffer CameraConstants : register(CB_CAMERA)
{
    float4x4 view;
    float4x4 projection;
    float4x4 viewProjection;
    float4x4 invViewProjection;
    float3   cameraPos;
    float    nearZ;
    float    farZ;
    /// @note 1 = 水面 PS で画面空間反射 (SSR) を追跡する。Water パスだけが書き、他パスは 0。
    float    waterSsrEnabled;
    /// @note 1 = 平行投影。深度バッファと視空間 Z の関係が射影で変わるため、
    /// @note 深度を線形化する側 (Space.hlsli の LinearizeDepth) が式を切り替える。
    float    isOrthographic;
    /// @note パスごとに意味が変わる枠。読む側は下の別名を使い、この名前では読まない。
    /// @note 別々のパスが別々の構造体で書くので同じ枠でも衝突しない。
    float    cameraPassFlag;
};

/// @note Shadow パスの意味。1 = Directional Auto Bake の影では風変形前の葉の形状を使う。
/// @note ShadowPass.cpp が PerFrameCB::cameraPassFlag へ書く。
#define stableLeafShadow cameraPassFlag
/// @note Water パスの意味。0 = 通常、1 = Wireframe Lit、2 = Wireframe Unlit。
/// @note WaterRenderPass.cpp が WaterCameraCB::wireframeMode へ書く。
#define waterWireframeMode cameraPassFlag

#endif /// @note CAMERA_CONSTANTS_HLSLI
