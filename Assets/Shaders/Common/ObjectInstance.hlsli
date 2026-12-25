/// @file    ObjectInstance.hlsli
/// @brief   通常インスタンスと常駐インスタンスへのアクセスを、色・深度・速度の各パスで共有する。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#include "Common/Binding.hlsli"
#ifndef FBZZ_COMMON_OBJECT_INSTANCE_HLSLI
#define FBZZ_COMMON_OBJECT_INSTANCE_HLSLI
#include "Binding.hlsli"
#include "BindlessIndices.hlsli"
#ifdef FBZZ_INSTANCED
struct ObjectInstance { float4x4 world; float4x4 worldInvTranspose; };
struct ObjectInstanceMotion { float4x4 world; float4x4 prevWorld; };
#ifdef FBZZ_RESIDENT_INSTANCES
#include "Common/VisibleInstanceId.hlsli"
/// @note 208 バイトのレイアウトは ResidentInstanceRecord と一致する。ID はビューが所有し、元の行は永続する。
struct ResidentInstanceRecord { float4x4 world; float4x4 normal; float4x4 previousWorld; float4 bounds; };
FBZZ_VS_SBUFFER(ResidentInstanceRecord,g_residentInstances,VS_SB_INSTANCE_SLOT);
FBZZ_VS_SBUFFER(uint,g_visibleInstanceIds,VS_SB_BUFFER0_SLOT);
cbuffer InstanceDrawOffset : register(FBZZ_REGISTER(b, CB_INSTANCE_DRAW_OFFSET_SLOT)) { uint g_instanceIdOffset; };
ObjectInstance FbzzObjectInstance(uint id)
{
    const ResidentInstanceRecord record=g_residentInstances[FbzzVisibleInstanceSlot(g_visibleInstanceIds[g_instanceIdOffset+id])];
    ObjectInstance result; result.world=record.world; result.worldInvTranspose=record.normal; return result;
}
ObjectInstanceMotion FbzzObjectInstanceMotion(uint id)
{
    const ResidentInstanceRecord record=g_residentInstances[FbzzVisibleInstanceSlot(g_visibleInstanceIds[g_instanceIdOffset+id])];
    ObjectInstanceMotion result; result.world=record.world; result.prevWorld=record.previousWorld; return result;
}
/// @brief この個体を LOD の境目や描画距離の端で混ぜる割合。PSInput::lodFade へ入れ、PS が ApplyLodDither へ渡す。
/// @note 受け取らない常駐シェーダー (FBZZ_INSTANCE_LOD_FADE を定義しない独自の材質) では、混ぜる間だけ 2 つの LOD が重なって描かれる。
float FbzzObjectInstanceLodFade(uint id)
{
    return FbzzVisibleInstanceFade(g_visibleInstanceIds[g_instanceIdOffset+id]);
}
#else
/// @note 通常の 128 バイトの行は、既存のインスタンスと速度バッチの契約を保つ。
FBZZ_VS_SBUFFER(ObjectInstance,gObjectInstances,VS_SB_INSTANCE_SLOT);
FBZZ_VS_SBUFFER(ObjectInstanceMotion,gObjectInstancesMotion,VS_SB_INSTANCE_SLOT);
ObjectInstance FbzzObjectInstance(uint id) { return gObjectInstances[id]; }
ObjectInstanceMotion FbzzObjectInstanceMotion(uint id) { return gObjectInstancesMotion[id]; }
#endif
#endif
#endif
