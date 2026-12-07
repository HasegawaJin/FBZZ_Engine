/// @file    ParticleTrailRibbons.cpp
/// @brief   パーティクルごとの Trail の帯を、頂点バッファへ転送して描画する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include "ParticleTrailRibbonBuilder.hpp"
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleColorSpace.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/TrailConstantsCB.hpp>

namespace fbzz::renderer::particle_draw {

/// @brief 1 エミッターぶんの per-particle Trail を、連続した帯 (リボン) として描く。
/// @brief ビルボードを履歴点へ並べる方式は太くすると粒の連なりが露見するので、履歴点を
/// @brief ポリラインとみなして Trail ノードと同じマイター接合で帯を張る。
/// @brief 色は帯の長さ方向へ colorStart → colorEnd を配る (Trail.hlsl の age)。粒子ごとの
/// @brief 色ゆらぎは 1 DrawCall へまとめる都合で乗らない (要るならビルボード方式を使う)。
void DrawParticleTrailRibbons(const RenderParticleInput& emitter, ParticleDrawRange particles, RenderPassContext& ctx)
{
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    if (!h.trailShader.IsValid() || !h.trailPSO.IsValid() || !emitter.runtime.texture.IsValid()) {
        return;
    }
    if (particles.Size() == 0) {
        return;
    }

    auto ribbonCB = emitter.runtime.trailRibbonCB;
    if (!ribbonCB.IsValid()) {
        ribbonCB = resources.Buffers().CreateConstant(sizeof(TrailCB));
    }
    if (!ribbonCB.IsValid()) {
        return;
    }

    // 履歴点を毎回組み直す作業領域は、フレームをまたいで使い回す。
    static ParticleTrailRibbonBuilder builder;
    const auto& vertices = builder.Build(particles, emitter.settings.trail, ctx.camera.m_position);
    if (vertices.empty()) {
        return;
    }

    TrailCB cb{};
    // 帯の根元 (粒子本体側) は本体と同じ色、先端は tint とフェードを掛けた色。
    // 色調整はオーサリング空間で掛けてから一度だけリニアへ落とす (ビルボードと同じ順序)。
    cb.colorStart = ParticleSrgbToLinear(emitter.settings.colorStart);
    cb.colorEnd = ParticleSrgbToLinear({
        emitter.settings.colorEnd.x * emitter.settings.trail.trailColorTint.x,
        emitter.settings.colorEnd.y * emitter.settings.trail.trailColorTint.y,
        emitter.settings.colorEnd.z * emitter.settings.trail.trailColorTint.z,
        emitter.settings.colorEnd.w * emitter.settings.trail.trailColorTint.w * emitter.settings.trail.trailAlphaScale,
    });
    cb.uvTiling = 1.0f;
    cb.flags = emitter.runtime.textureIsSrgb ? kTrailFlagSrgbTexture : 0u;
    const auto ribbonVB = resources.Lifetime().AcquireOwnedSystem<ParticleResources>().particleTrailVertexPool.Acquire(
        resources, vertices.size(), static_cast<std::uint32_t>(sizeof(TrailVertex)));
    if (!ribbonVB.IsValid()) {
        return;
    }
    resources.Update(ribbonCB, &cb, sizeof(cb));
    resources.Update(ribbonVB, vertices.data(), vertices.size() * sizeof(TrailVertex));

    renderer::DrawCall dc;
    dc.vertexBuffer = ribbonVB;
    dc.vertexCount  = static_cast<uint32_t>(vertices.size());
    dc.shader       = h.trailShader;
    dc.pipelineState = h.trailPSO;
    dc.layer        = renderer::RenderLayer::TRANSPARENT_LAYER;
    dc.constantBuffers[cb::CAMERA] = h.frameCB;
    dc.constantBuffers[cb::MATERIAL] = ribbonCB;
    dc.textures[srv::ALBEDO]  = emitter.runtime.texture;
    SubmitCounted(ctx, dc);
}

} // namespace fbzz::renderer::particle_draw
