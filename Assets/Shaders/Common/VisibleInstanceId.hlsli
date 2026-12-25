/// @file    VisibleInstanceId.hlsli
/// @brief   配置物の可視 ID。配置スロットと、LOD を混ぜる途中の画素の残し方を 1 つの uint に詰める。
/// @author  Hasegawa Jin
/// @date    2026-12-23
/// @note LAYOUT: Graphics の InstanceLodRules.hpp にある PackVisibleInstance と一致させること。
#ifndef FBZZ_COMMON_VISIBLE_INSTANCE_ID_HLSLI
#define FBZZ_COMMON_VISIBLE_INSTANCE_ID_HLSLI

static const uint FBZZ_INSTANCE_SLOT_BITS = 20u;
static const uint FBZZ_INSTANCE_FULL_COVERAGE = 2047u; ///< @note 画素を残す割合の段数。全画素を残すことを表す。
static const uint FBZZ_INSTANCE_COMPLEMENT_BIT = 0x80000000u; ///< @note 詳細な側の LOD が残さなかった画素だけを描く。

/// @param coverage 詳細な側の LOD が残す画素の割合 [1 / 2047]。0 は混ぜずに全画素を描く。
/// @param complement 粗い側の LOD なら true。
uint FbzzPackVisibleInstance(uint slot, uint coverage, bool complement)
{
    return slot | (coverage << FBZZ_INSTANCE_SLOT_BITS) | (complement ? FBZZ_INSTANCE_COMPLEMENT_BIT : 0u);
}

/// @brief 常駐する配置の行 (ResidentInstanceRecord) の番号。
uint FbzzVisibleInstanceSlot(uint visible)
{
    return visible & ((1u << FBZZ_INSTANCE_SLOT_BITS) - 1u);
}

/// @brief ApplyLodDither へ渡す値。0 は全画素、正は詳細な側、負は粗い側。
float FbzzVisibleInstanceFade(uint visible)
{
    const float coverage = float((visible >> FBZZ_INSTANCE_SLOT_BITS) & FBZZ_INSTANCE_FULL_COVERAGE) / float(FBZZ_INSTANCE_FULL_COVERAGE);
    return (visible & FBZZ_INSTANCE_COMPLEMENT_BIT) != 0u ? -coverage : coverage;
}

#endif
