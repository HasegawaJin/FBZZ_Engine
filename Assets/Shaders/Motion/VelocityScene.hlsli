/// @file    VelocityScene.hlsli
/// @brief   Velocity パスが完成済みシーン深度 (t7) を読み、静止物に隠れた画素を捨てる共通処理。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 入力は texSceneDepth (t7) と Constants.hlsli の nearZ / farZ / isOrthographic。出力は discard のみ。
/// @note Velocity.hlsl / VelocitySkinned.hlsl が共有する。深度比較の式は Common/Space.hlsli の VelocitySceneOccluded。
#ifndef VELOCITY_SCENE_HLSLI
#define VELOCITY_SCENE_HLSLI

#include "Common/Constants.hlsli"
#include "Common/Space.hlsli"
#include "Platform/Backend.hlsli"
#include "Common/BindlessIndices.hlsli"

/// @note t7 = 完成したシーン深度 (Reversed-Z)。静止物は速度を描かないので、Velocity RT 自身の深度には居ない。
FBZZ_TEX2D_T(float, texSceneDepth, TEX_DEPTH_SLOT);

/// @brief 静止物の裏に隠れた画素を捨てる。捨てないと手前の壁に奥の物体の速度が書かれ、壁がぶれる。
/// @note 本描画はジッター込み、速度はジッター無しで描くので深度がわずかにずれる。視空間で 1% + 2 cm の余裕を取る。
void DiscardIfOccludedByScene(float4 svPosition)
{
    const float sceneDepth = texSceneDepth.Load(int3(int2(svPosition.xy), 0));
    if (VelocitySceneOccluded(svPosition.z, sceneDepth, nearZ, farZ, isOrthographic)) discard;
}

#endif ///< @note VELOCITY_SCENE_HLSLI
