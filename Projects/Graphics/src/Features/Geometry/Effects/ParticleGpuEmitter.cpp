/// @file    ParticleGpuEmitter.cpp
/// @brief   GPU シミュレーション粒子のディスパッチ・ソート・描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
#include <algorithm>
#include <bit>

namespace fbzz::renderer {

uint32_t GetGpuParticleSortCapacity(ParticleSortMode mode, int particleCapacity, const RenderPassHandles& handles)
{
    if (mode == ParticleSortMode::None || particleCapacity <= 0) {
        return 0;
    }
    const bool hasSortShaders = handles.particleGpuSortKeysCS.IsValid()
        && handles.particleGpuSortStepCS.IsValid()
        && handles.particleGpuSortLocalCS.IsValid();
    if (!hasSortShaders) {
        return 0;
    }

    // Bitonic ソートは 2 のべき乗で動き、ローカルソートは常に 1 グループを処理する。
    return std::bit_ceil((std::max)(PARTICLE_SORT_BLOCK, static_cast<uint32_t>(particleCapacity)));
}

namespace particle_draw {
namespace {

/// @brief 描画予算にかかわらず、GPU 上の粒子プールを進める。
void DispatchGpuParticleSimulation(const RenderParticleInput& emitter, uint32_t particleCapacity, RenderPassContext& ctx)
{
    auto& resources = ctx.resources;
    auto constants = emitter.simulation;
    constants.viewProjection = MakeJitteredViewProjection(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    constants.screenWidth = static_cast<float>(ctx.width);
    constants.screenHeight = static_cast<float>(ctx.height);
    resources.Update(emitter.runtime.gpuEmitterCB, &constants, sizeof(constants));

    // HLSL 側の ParticleGpuSim.cs.hlsl とスレッドグループ幅を揃える。
    constexpr uint32_t SIMULATION_THREADS_PER_GROUP = 64;
    ComputeCall call;
    call.shader = ctx.handles.particleGpuSimCS;
    call.constantBuffers[cb::PARTICLE_EMITTER] = emitter.runtime.gpuEmitterCB;
    call.srvBuffers[srv::GPU_SPAWN] = emitter.runtime.gpuSpawnBuffer;
    call.srvBuffers[srv::PARTICLE_FORCES] = emitter.runtime.gpuForceBuffer;
    call.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::DECAL_DEPTH));
    // 速度場の Texture3D を束縛し、Texture2D の null ディスクリプタが入るのを防ぐ。
    call.srvInputs[srv::VELOCITY_FIELD] = emitter.velocityField;
    call.uavBuffers[StructuredUavIndex(uav::GPU_PARTICLES)] = emitter.runtime.gpuParticleBuffer;
    call.dispatchX = (particleCapacity + SIMULATION_THREADS_PER_GROUP - 1u) / SIMULATION_THREADS_PER_GROUP;
    call.dispatchY = 1;
    call.dispatchZ = 1;
    ctx.commands.Dispatch(call, resources);
    // Dispatch が解除した描画先を復元し、後続の Draw を HDR に出す。
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
}

/// @brief ビューごとに、粒子本体を動かさずソートキーと添字を並べ替える。
/// @return ソート用の結果バッファが必要だが存在しない場合は false。
bool PrepareGpuParticleOrder(const RenderParticleInput& emitter, int particleCapacity, RenderPassContext& ctx)
{
    const auto& handles = ctx.handles;
    const uint32_t paddedCount = GetGpuParticleSortCapacity(emitter.settings.sortMode, particleCapacity, handles);
    if (paddedCount == 0) {
        return true;
    }
    if (!emitter.runtime.gpuSortBuffer.IsValid()) {
        // 描画シェーダーはソート有効時に結果 SRV を参照する。未バインドで全粒子が 0 番を読むのを防ぐ。
        return false;
    }
    if (!emitter.runtime.gpuSortCB.IsValid()) {
        return true;
    }

    auto& resources = ctx.resources;
    GpuParticleSortCB sortConstants{};
    sortConstants.cameraPos = ctx.camera.m_position;
    sortConstants.aliveCount = static_cast<uint32_t>(particleCapacity);
    sortConstants.paddedCount = paddedCount;
    sortConstants.backToFront = emitter.settings.sortMode == ParticleSortMode::BackToFront ? 1u : 0u;
    const uint32_t groupCount = paddedCount / PARTICLE_SORT_BLOCK;
    const auto dispatchSortStage = [&](ResourceHandle<ShaderTag> shader,
                                       uint32_t stageWidth, uint32_t comparisonDistance, bool bindParticles) {
        sortConstants.stageK = stageWidth;
        sortConstants.stageJ = comparisonDistance;
        resources.Update(emitter.runtime.gpuSortCB, &sortConstants, sizeof(sortConstants));
        ComputeCall call;
        call.shader = shader;
        call.constantBuffers[cb::PARTICLE_SORT] = emitter.runtime.gpuSortCB;
        if (bindParticles) {
            call.srvBuffers[srv::GPU_PARTICLES] = emitter.runtime.gpuParticleBuffer;
        }
        call.uavBuffers[StructuredUavIndex(uav::GPU_SORT)] = emitter.runtime.gpuSortBuffer;
        call.dispatchX = groupCount;
        ctx.commands.Dispatch(call, resources);
    };

    dispatchSortStage(handles.particleGpuSortKeysCS, 0u, 0u, true);
    for (uint32_t stageWidth = 2u;; stageWidth <<= 1) {
        for (uint32_t distance = stageWidth >> 1; distance > 0u; distance >>= 1) {
            if (distance <= PARTICLE_SORT_BLOCK / 2u) {
                // 比較対象が同じグループ内に収まったら、残った段をグループ共有メモリで処理する。
                dispatchSortStage(handles.particleGpuSortLocalCS, stageWidth, distance, false);
                break;
            }
            dispatchSortStage(handles.particleGpuSortStepCS, stageWidth, distance, false);
        }
        if (stageWidth == paddedCount) {
            break;
        }
    }
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    return true;
}

} // namespace

void TickGpuEmitter(const RenderParticleInput& emitter, ResourceHandle<TextureTag> sceneColor,
    RenderPassContext& ctx, bool drawVisible)
{
    const int particleCapacity = (std::max)(emitter.settings.maxParticles, 1);
    if (emitter.simulate) {
        DispatchGpuParticleSimulation(emitter, static_cast<uint32_t>(particleCapacity), ctx);
    }

    if (!drawVisible) {
        return;
    }
    if (!PrepareGpuParticleOrder(emitter, particleCapacity, ctx)) {
        return;
    }

    const int drawCount = (std::min)(emitter.drawCount, particleCapacity);
    const auto& h = ctx.handles;

    // メッシュパーティクル (インスタンス描画)
    // CPU 経路は粒子 1 個につき DrawCall 1 本だが、GPU では粒子データが既に
    // StructuredBuffer を参照し、予算内の粒子を 1 回のインスタンス描画で提出する。
    if (emitter.settings.meshParticle) {
        if (!h.particleGpuMeshShader.IsValid() || !h.meshTrailPSO.IsValid() || !emitter.meshVertices.IsValid() || !emitter.meshIndices.IsValid()) {
            return;
        }
        renderer::DrawCall meshDc;
        meshDc.vertexBuffer = emitter.meshVertices;
        meshDc.indexBuffer  = emitter.meshIndices;
        meshDc.indexCount   = emitter.meshIndexCount;
        meshDc.vertexCount  = emitter.meshVertexCount;
        meshDc.shader       = h.particleGpuMeshShader;
        // ビルボード用 PSO は頂点レイアウトを持たない。メッシュ残像と同じ
        // (標準頂点レイアウト + ALPHA_BLEND + DEPTH_READ) を流用する。
        meshDc.pipelineState = h.meshTrailPSO;
        meshDc.layer = renderer::RenderLayer::TRANSPARENT_LAYER;
        meshDc.constantBuffers[cb::CAMERA] = h.frameCB;
        meshDc.constantBuffers[kParticleConstantSlot] = emitter.runtime.renderCB;
        meshDc.textures[srv::ALBEDO]  = emitter.runtime.texture;
        // t14
        meshDc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = emitter.runtime.gpuParticleBuffer;
        // t15 (ソート無効時は無効ハンドル)
        meshDc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = emitter.runtime.gpuSortBuffer;
        meshDc.instanceCount = static_cast<uint32_t>(drawCount);
        SubmitCounted(ctx, meshDc);
        return;
    }

    // SV_VertexID ベース描画: 頂点バッファなし、VS が `StructuredBuffer<GpuParticle>` を t14 で読む。
    // .mat がシェーダーを指していれば CPU 経路と同じようにそれで描く。
    // 頂点バッファを持たないので、差すシェーダーは `#define FBZZ_PARTICLE_GPU` 付きで
    // ParticleMaterial.hlsli を include していること (CPU 用を差すと何も出ない)。
    const auto gpuShader = emitter.runtime.customShader.IsValid()
        ? emitter.runtime.customShader
        : h.particleGpuShader;
    const auto gpuPSO = SelectParticlePSO(emitter, h.particleGpuPSO, h.particleGpuAlphaPSO,
                                          h.particleGpuPremultipliedPSO);
    if (!gpuShader.IsValid() || !gpuPSO.IsValid() || !emitter.runtime.texture.IsValid()) {
        return;
    }

    const ParticleViewDraws::Gpu record{
        ReadParticleBindings(emitter), emitter.runtime.gpuParticleBuffer, emitter.runtime.gpuSortBuffer, drawCount,
    };
    auto draw = MakeGpuParticleBillboardDraw(record, h, gpuShader, gpuPSO);
    BindParticleColorInputs(draw, emitter, sceneColor, ctx);
    SubmitCounted(ctx, draw);
    ctx.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS).gpu.push_back(record);
}

} // namespace particle_draw
} // namespace fbzz::renderer
