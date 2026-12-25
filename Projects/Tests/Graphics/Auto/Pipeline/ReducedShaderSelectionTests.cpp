/// @file    ReducedShaderSelectionTests.cpp
/// @brief   使わない計算を省いたシェーダーを、使ってよいビューとエミッターだけに選ぶことの検証。
/// @author  Hasegawa Jin
/// @date    2026-12-24
///
/// @note 省いた版は、要る計算が 1 つでもあると色が変わる。迷ったら元のシェーダーを選ぶ側へ倒れていることを確かめる。
/// @note ライティングのシェーダーの選択は ForwardOpaqueDepthTests.cpp が、色が同じことは DeferredEmissionTests.cpp が実 GPU で確かめる。
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <TestKit/TestKit.hpp>
#include <cstdint>

namespace r = fbzz::renderer;

namespace fbzz::tests {
namespace {

/// @brief SSR は、水域の表かライトプローブが 1 つでも結び付いていれば、その計算を持つシェーダーを選ぶ。
TEST(ReducedShaderSelectionTest, SsrUsesTheFullShaderForAnyBoundMedium)
{
    r::PostProcessResources post;
    post.ssrShader.id = 1;
    post.ssrMediumShader.id = 2;
    const auto select = [&](const auto& bind) {
        r::ComputeCall call;
        bind(call);
        return r::SelectSsrShader(post, call);
    };
    const auto bindWater = [](r::ComputeCall& call) { call.srvBuffers[r::srv::WATER_MEDIUM_TABLE].id = 3; };
    EXPECT_EQ(select([](r::ComputeCall&) {}), post.ssrShader);
    EXPECT_EQ(select(bindWater), post.ssrMediumShader);
    EXPECT_EQ(select([](r::ComputeCall& call) { call.srvInputs[r::srv::LIGHT_PROBE_SH].id = 3; }), post.ssrMediumShader);
    EXPECT_EQ(select([](r::ComputeCall& call) { call.srvInputs[r::srv::LIGHT_PROBE_SH_OUTER].id = 3; }), post.ssrMediumShader);

    // 元のシェーダーを読めていないビューは、省いた版で描く。
    post.ssrMediumShader = {};
    EXPECT_EQ(select(bindWater), post.ssrShader);
}

/// @brief CPU 粒子は、使う機能が増えるにつれて、色だけ・点光源つき・全機能のシェーダーへ移る。
TEST(ReducedShaderSelectionTest, ParticlesUseTheSmallestShaderThatKnowsTheirFeatures)
{
    r::ParticleResources particles;
    particles.particleCpuInstanceShader.id = 1;
    particles.particleCpuInstancePlainShader.id = 2;
    particles.particleCpuInstanceLitShader.id = 3;
    const auto select = [&](uint32_t flags, r::ClusterLightMode mode = r::ClusterLightMode::Clustered) {
        return r::SelectParticleInstanceShader(particles, flags, mode);
    };

    // 合成の種類・色の符号化・アルファの取り出し方は、どの版も知っている。
    const uint32_t appearance = r::kParticleFxAdditive | r::kParticleFxPremultiplied | r::kParticleFxSrgbTexture
        | (r::kParticleAlphaMask << r::kParticleAlphaShift);
    EXPECT_EQ(select(0u), particles.particleCpuInstancePlainShader);
    EXPECT_EQ(select(appearance), particles.particleCpuInstancePlainShader);
    EXPECT_EQ(select(appearance | r::kParticleFxPunctual), particles.particleCpuInstanceLitShader);
    EXPECT_EQ(select(r::kParticleFxPunctual, r::ClusterLightMode::Legacy), particles.particleCpuInstanceLitShader);

    // 光源を標本で間引くビューでは、点光源を受ける粒子だけが元のシェーダーを使う。
    EXPECT_EQ(select(r::kParticleFxPunctual, r::ClusterLightMode::SAMPLED), particles.particleCpuInstanceShader);
    EXPECT_EQ(select(appearance, r::ClusterLightMode::SAMPLED), particles.particleCpuInstancePlainShader);

    // 計算の重い機能は、1 つでも立っていれば全機能のシェーダーが要る。
    for (const uint32_t feature : {r::kParticleFxDistortion, r::kParticleFxSixWay, r::kParticleFxMotionVector, r::kParticleFxReceiveShadow,
             r::kParticleFxVolumetric, r::kParticleFxDistortionMap, r::kParticleFxSixWayMaps, r::kParticleFxSixWayColorMaps}) {
        SCOPED_TRACE(feature);
        EXPECT_EQ(select(feature), particles.particleCpuInstanceShader);
        EXPECT_EQ(select(feature | r::kParticleFxPunctual), particles.particleCpuInstanceShader);
    }
}

} // namespace
} // namespace fbzz::tests
