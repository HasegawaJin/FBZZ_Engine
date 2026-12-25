/// @file    ParticleCpuInstancesPlain.hlsl
/// @brief   テクスチャと色だけで描く CPU 粒子用。色は ParticleCpuInstances.hlsl と同じ。
/// @author  Hasegawa Jin
/// @date    2026-12-24
/// @note 計算の重い機能か点光源を使うエミッターには使わないこと。機能の印を見て、パスが選ぶ。
/// @see Projects/Graphics/src/Features/Geometry/Effects/ParticleCpuEmitter.cpp
#define FBZZ_PARTICLE_EXCLUDED_FEATURES (FBZZ_PFX_HEAVY_FEATURES | FBZZ_PFX_PUNCTUAL)
#include "Material/Effects/ParticleCpuInstances.hlsl"
