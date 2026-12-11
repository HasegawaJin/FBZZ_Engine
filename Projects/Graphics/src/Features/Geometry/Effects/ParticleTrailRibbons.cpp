/// @file    ParticleTrailRibbons.cpp
/// @brief   パーティクルごとの Trail の帯を、頂点バッファへ転送して描画する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include "ParticleTrailRibbonBuilder.hpp"
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleColorSpace.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/TrailConstantsCB.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer::particle_draw {

/// @brief 1 エミッターぶんの per-particle Trail を、連続した帯 (リボン) として描く。
/// @brief ビルボードを履歴点へ並べる方式は太くすると粒の連なりが露見するので、履歴点を
/// @brief ポリラインとみなして Trail ノードと同じマイター接合で帯を張る。
/// @brief 色は帯の長さ方向へ colorStart → colorEnd を配る (Trail.hlsl の age)。粒子ごとの
/// @brief 色ゆらぎは 1 DrawCall へまとめる都合で乗らない (要るならビルボード方式を使う)。
void DrawParticleTrailRibbons(const RenderParticleInput& emitter, ParticleDrawRange particles, const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // 粒子ごとの履歴の点から、連続した帯 (リボン) を作って描く。ビルボードを点に並べる方式では、太くすると粒の連なりが目立つため、折れ線として帯を張る。色は帯の長さ方向に colorStart から colorEnd へ変わる。粒子ごとの色のばらつきは、1 回の描画命令にまとめる都合で反映されない。
    auto& resources = parts.visibility.core.Resources();
    const auto& common = parts.visibility.core.Owner<CommonRenderResources>();
    const auto& trailResources = parts.visibility.core.Owner<TrailResources>();
    // 帯を描くシェーダー・PSO・テクスチャが無ければ描けないので戻る。粒子が 0 個のときも描くものが無い。
    if (!trailResources.trailShader.IsValid() || !trailResources.trailPSO.IsValid() || !emitter.runtime.texture.IsValid()) {
        return;
    }
    if (particles.Size() == 0) {
        return;
    }

    // 帯用の定数バッファーが無ければ、その場で作る。
    auto ribbonCB = emitter.runtime.trailRibbonCB;
    if (!ribbonCB.IsValid()) {
        ribbonCB = resources.Buffers().CreateConstant(sizeof(TrailCB));
    }
    if (!ribbonCB.IsValid()) {
        return;
    }

    // 履歴点を毎回組み直す作業領域は、フレームをまたいで使い回す。Build の結果は次の Build までしか有効でないので、スレッドごとに別の領域を持つ (thread_local)。
    thread_local ParticleTrailRibbonBuilder builder;
    const auto& vertices = builder.Build(particles, emitter.settings.trail, parts.visibility.core.GetCamera().m_position);
    if (vertices.empty()) {
        return;
    }

    // 帯の色などの定数を作る。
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
    // 帯の頂点バッファーを、プールから借りる。借りられなければ描かない。
    const auto ribbonVB = resources.Lifetime().AcquireOwnedSystem<ParticleResources>().particleTrailVertexPool.Acquire(
        resources, vertices.size(), static_cast<std::uint32_t>(sizeof(TrailVertex)));
    if (!ribbonVB.IsValid()) {
        return;
    }
    // 定数と頂点を GPU のバッファーへ書き込む。
    resources.Update(ribbonCB, &cb, sizeof(cb));
    resources.Update(ribbonVB, vertices.data(), vertices.size() * sizeof(TrailVertex));

    // 帯の描画命令。透明物のレイヤーとして、カメラ定数・材質 (帯の色) の定数・テクスチャを渡して提出する。
    renderer::DrawCall dc;
    dc.vertexBuffer = ribbonVB;
    dc.vertexCount  = static_cast<uint32_t>(vertices.size());
    dc.shader       = trailResources.trailShader;
    dc.pipelineState = trailResources.trailPSO;
    dc.layer        = renderer::RenderLayer::TRANSPARENT_LAYER;
    dc.constantBuffers[cb::CAMERA] = common.frameCB;
    dc.constantBuffers[cb::MATERIAL] = ribbonCB;
    dc.textures[srv::ALBEDO]  = emitter.runtime.texture;
    SubmitCounted(parts.visibility.core, out, dc);
}

} // namespace fbzz::renderer::particle_draw
