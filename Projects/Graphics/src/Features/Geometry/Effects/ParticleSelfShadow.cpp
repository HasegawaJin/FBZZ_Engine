/// @file    ParticleSelfShadow.cpp
/// @brief   パーティクルの自己影。光源視点の密度 RT の準備と、エミッターごとの密度の積算。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>

namespace fbzz::renderer::particle_draw {

bool PrepareParticleSelfShadowTarget(const GeometryDrawParts& parts, bool& inoutClearedThisPass)
{
    // 自己影 (粒子の塊が、自分自身に落とす影) の準備をする関数。光源から見た粒子の密度を積むテクスチャを、そのパスで 1 回だけクリアし、光源側のカメラ定数を書く。
    // 必要なシェーダー・テクスチャ・定数バッファーがそろっていれば true。
    auto& resources = parts.visibility.core.Resources();
    const auto& particles = parts.visibility.core.Owner<ParticleResources>();
    if (!particles.particleSelfShadowShader.IsValid()) {
        return false;
    }
    if (!particles.particleSelfShadowRT.IsValid() || !particles.particleSelfShadowFrameCB.IsValid()) {
        return false;
    }

    // まだこのパスで準備していなければ、密度のテクスチャを 0 でクリアし、光源視点の定数を書く。2 回目以降は、前のエミッターの密度の上に積み重ねるため、クリアしない。
    if (!inoutClearedThisPass) {
        parts.visibility.core.Commands().SetRenderTarget(particles.particleSelfShadowRT, resources);
        // 密度 0 でクリア。alpha=1 は積算へ影響しないが、他所で読み違えないよう明示する。
        parts.visibility.core.Commands().Clear({ 0.0f, 0.0f, 0.0f, 1.0f });
        parts.visibility.core.Commands().SetRenderTarget(parts.visibility.core.Res().Target(resname::HDR), resources);

        // b0 を光源視点へ差し替える CB。VS が view の列 0/1 から右/上を取るので、
        // これだけでビルボードが光源へ正対する (シャドウマップと同じ扱いになる)。
        PerFrameCB lightFrame{};
        lightFrame.view = parts.visibility.core.PassInputs().Lighting().lightView;
        lightFrame.viewProjection = parts.visibility.core.PassInputs().Lighting().lightVP;
        lightFrame.cameraPos = parts.visibility.core.PassInputs().Lighting().lightEyePos;
        lightFrame.nearZ = 1.0f;
        lightFrame.farZ = 1000.0f;
        resources.Update(particles.particleSelfShadowFrameCB, &lightFrame, sizeof(lightFrame));
        inoutClearedThisPass = true;
    }
    return true;
}

/// @brief 1 エミッターぶんの密度を光源側 RT へ積む。
/// @brief 呼ぶ位置が重要: 頂点バッファをアップロードした直後、本番描画の前
/// @brief (密度は「実際に描くのと同じ形」で測らないと意味がない)。
/// @brief 光源行列は専用 CB から渡す。共通のフレーム定数 (frameCB) を書き換えると後続の全パスへ漏れる。
/// @brief 自己影に含まれるのは「自分自身 + 先に処理されたエミッター」まで。単一エミッターの
/// @brief 煙・雲では完全に正しく、重ねた場合だけ順序依存が残る (完全にすると粒子数ぶんの
/// @brief メモリを二重に持つことになるのでこの近似を採る)。
void AccumulateParticleSelfShadowDensity(const RenderParticleInput& emitter, int quadCount,
                                         renderer::ResourceHandle<renderer::BufferTag> vertexBuffer,
                                         const GeometryDrawParts& parts)
{
    // エミッター 1 つぶんの粒子を、光源から見た密度のテクスチャへ描き足す (加算) 関数。粒子が重なるほど値が大きくなり、光が通りにくい (影が濃い) 部分を表す。
    auto& resources = parts.visibility.core.Resources();
    auto& renderer = parts.visibility.core.Commands();
    const auto& particles = parts.visibility.core.Owner<ParticleResources>();
    if (quadCount <= 0 || !emitter.runtime.texture.IsValid()
        || !vertexBuffer.IsValid() || !particles.particleIB.IsValid() || !particles.particlePSO.IsValid()) {
        return;
    }

    renderer.SetRenderTarget(particles.particleSelfShadowRT, resources);
    // 密度の描画命令。頂点バッファーと共通のインデックスバッファーを使い、専用のシェーダーで粒子のテクスチャのアルファなどから密度を書く。
    renderer::DrawCall dc;
    dc.vertexBuffer = vertexBuffer;
    dc.indexBuffer  = particles.particleIB;
    dc.indexCount   = static_cast<uint32_t>(quadCount) * BILLBOARD_TRIANGLE_VERTICES;
    dc.shader       = particles.particleSelfShadowShader;
    // ADDITIVE + DEPTH_READ。光源側 RT に深度は無いので比較も書き込みも起きない。
    dc.pipelineState = particles.particlePSO;
    dc.constantBuffers[cb::CAMERA] = particles.particleSelfShadowFrameCB;
    dc.constantBuffers[kParticleConstantSlot] = emitter.runtime.renderCB;
    dc.textures[srv::ALBEDO]  = emitter.runtime.texture;
    renderer.Submit(dc, resources);
    // 本番描画へ戻す。呼び出し側が続けて HDR RT へ描くため、ここで必ず張り直す。
    renderer.SetRenderTarget(parts.visibility.core.Res().Target(resname::HDR), resources);
}

} // namespace fbzz::renderer::particle_draw
