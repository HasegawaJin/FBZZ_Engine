/// @file    SoftFurFinSkinnedSelection.hlsl
/// @brief   エンジンの形状・風・被覆を共有する、プロジェクト用 Fiber ファミリーのラッパー。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#define FIBER_FIN 1
#define FIBER_PASS 4
#define FIBER_SKINNED 1
#define FBZZ_FIBER_MATERIAL_FIELDS "Samples/SurfaceExamples/Fiber/AppearanceFields.hlsli"
#define FBZZ_FIBER_APPEARANCE "Samples/SurfaceExamples/Fiber/SoftFurAppearance.hlsli"
/// @note オフラインのプリコンパイルは、文字どおりの include だけを走査する。ここにある無効な依存は、フックを二重に include せずに、キャッシュを最新に保つためのもの。
#if 0
#include "Samples/SurfaceExamples/Fiber/AppearanceFields.hlsli"
#include "Samples/SurfaceExamples/Fiber/SoftFurAppearance.hlsli"
#endif
#include "Fiber/FiberSurface.hlsli"
