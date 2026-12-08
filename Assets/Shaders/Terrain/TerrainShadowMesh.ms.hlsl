/// @file    TerrainShadowMesh.ms.hlsl
/// @brief   インデックス描画の影パスと同じ深度投影を使う、地形メッシュレット。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#define FBZZ_TERRAIN_MESHLET_SHADOW 1
#include "Pipeline/Shadow/ShadowMap.hlsl"
#include "Terrain/TerrainMeshlet.hlsli"
