/// @file    StripeFurFinSkinnedSelection.hlsl
/// @brief   エンジンの形状・風・被覆を共有する、プロジェクト用 Fiber ファミリーのラッパー。
/// @author  Hasegawa Jin
/// @date    2026-10-21
#define FIBER_FIN 1
#define FIBER_PASS 4
#define FIBER_SKINNED 1
#define FBZZ_FIBER_MATERIAL_FIELDS "Examples/Fiber/AppearanceFields.hlsli"
#define FBZZ_FIBER_APPEARANCE "Examples/Fiber/StripeFurAppearance.hlsli"
#include "Fiber/FiberSurface.hlsli"
