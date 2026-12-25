/// @file    ParticleCpuInstancesLit.hlsl
/// @brief   テクスチャと色に点光源だけを足して描く CPU 粒子用。色は ParticleCpuInstances.hlsl と同じ。
/// @author  Hasegawa Jin
/// @date    2026-12-24
/// @note 計算の重い機能を使うエミッターと、光源を標本で間引いているビューには使わないこと。機能の印と光源の渡し方を見て、パスが選ぶ。
/// @see Projects/Graphics/src/Features/Geometry/Effects/ParticleCpuEmitter.cpp
#define FBZZ_PARTICLE_EXCLUDED_FEATURES FBZZ_PFX_HEAVY_FEATURES
#define FBZZ_NO_MANY_LIGHTS 1
#include "Material/Effects/ParticleCpuInstances.hlsl"
