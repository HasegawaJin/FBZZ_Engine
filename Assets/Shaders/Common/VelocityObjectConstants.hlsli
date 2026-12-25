/// @file    VelocityObjectConstants.hlsli
/// @brief   Velocity パスが b1 に束ねる VelocityObjectConstants の単一定義。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note b1 は通常 ObjectConstants (Common/Constants.hlsli) だが、Velocity パスは法線を扱わないので
/// @note 2 枠目を worldInvTranspose ではなく prevWorld として読む。別の意味で読むのでこの名前で宣言する。
/// @note Velocity.hlsl / VelocitySkinned.hlsl は #include より前に FBZZ_OBJECT_CONSTANTS を定義して
/// @note Constants.hlsli 側の ObjectConstants を抑え、このファイルを include する。
/// @note レイアウトは VelocityPass.cpp の VelocityObjectCB と完全に一致させる (PerObjectCB と同じ 160 bytes)。
#ifndef VELOCITY_OBJECT_CONSTANTS_HLSLI
#define VELOCITY_OBJECT_CONSTANTS_HLSLI

#include "Common/Binding.hlsli"

cbuffer VelocityObjectConstants : register(CB_OBJECT)
{
    float4x4 world;
    float4x4 prevWorld;
    /// @note ObjectConstants::objectParams と同じ意味。スキンド版の GPU パレット選択が読む。
    float4   objectParams;
    /// @note ObjectConstants::objectTint と同じ位置の枠。速度は色を使わない。
    float4   objectTint;
};

#endif /// @note VELOCITY_OBJECT_CONSTANTS_HLSLI
