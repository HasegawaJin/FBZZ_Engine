/// @file    ParticleCurve.hpp
/// @brief   Reflection が値型として読み書きする Graphics のパーティクル曲線型を scene 名前空間へ取り込む。
/// @author  Hasegawa Jin
/// @date    2026-08-24
#pragma once
#include <Graphics/Frame/RenderData/Effects/ParticleCurve.hpp>
namespace fbzz::scene {
using renderer::ParticleCurveKey;
using renderer::kMaxParticleCurveKeys;
using renderer::ParticleCurveInterpolation;
using renderer::ApplyCurveInterpolation;
using renderer::ParticleCurve;
using renderer::ParticleGradientKey;
using renderer::ParticleGradient;
}
