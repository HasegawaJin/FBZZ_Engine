/// @file    ParticleGpuEmitter.cpp
/// @brief   GPU シミュレーション粒子のディスパッチ・ソート・描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
#include <algorithm>
#include <bit>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

uint32_t GetGpuParticleSortCapacity(ParticleSortMode mode, int particleCapacity, const ParticleResources& particles)
{
    // GPU でソートするときの、ソート配列の要素数を返す関数。ソートしない設定、粒子が 0 個、ソート用シェーダーが無いときは 0 を返す。
    if (mode == ParticleSortMode::None || particleCapacity <= 0) {
        return 0;
    }
    const bool hasSortShaders = particles.particleGpuSortKeysCS.IsValid()
        && particles.particleGpuSortStepCS.IsValid()
        && particles.particleGpuSortLocalCS.IsValid();
    if (!hasSortShaders) {
        return 0;
    }

    // Bitonic ソートは 2 のべき乗で動き、ローカルソートは常に 1 グループを処理する。
    // 2 のべき乗に切り上げる (最低でもソートの 1 ブロック分)。ソートの方式 (バイトニックソート) が、要素数が 2 のべき乗のときに動くため。
    return std::bit_ceil((std::max)(PARTICLE_SORT_BLOCK, static_cast<uint32_t>(particleCapacity)));
}

namespace particle_draw {
namespace {

/// @brief 描画予算にかかわらず、GPU 上の粒子プールを進める。
void DispatchGpuParticleSimulation(const RenderParticleInput& emitter, uint32_t particleCapacity, const GeometryDrawParts& parts)
{
    // GPU 上の粒子の動き (生成・移動・寿命など) を、コンピュートシェーダーで 1 回進める関数。描画する・しないに関係なく、毎フレーム進める。
    // エミッターのシミュレーション用の定数 (行列・画面の大きさなど) を更新する。
    auto& resources = parts.visibility.core.Resources();
    auto constants = emitter.simulation;
    constants.viewProjection = MakeJitteredViewProjection(parts.visibility.core.GetCamera(), parts.visibility.core.Layout().taaJitterNdcX, parts.visibility.core.Layout().taaJitterNdcY);
    constants.screenWidth = static_cast<float>(parts.visibility.core.Layout().width);
    constants.screenHeight = static_cast<float>(parts.visibility.core.Layout().height);
    resources.Update(emitter.runtime.gpuEmitterCB, &constants, sizeof(constants));

    // HLSL 側の ParticleGpuSim.cs.hlsl とスレッドグループ幅を揃える。
    constexpr uint32_t SIMULATION_THREADS_PER_GROUP = 64;
    // コンピュート呼び出しを組み立てる。入力は、新しく生む粒子の情報・力・深度 (衝突判定用)・速度場。出力は粒子のバッファー (UAV: シェーダーが書き込める)。
    ComputeCall call;
    call.shader = parts.visibility.core.Owner<ParticleResources>().particleGpuSimCS;
    call.constantBuffers[cb::PARTICLE_EMITTER] = emitter.runtime.gpuEmitterCB;
    call.srvBuffers[srv::GPU_SPAWN] = emitter.runtime.gpuSpawnBuffer;
    call.srvBuffers[srv::PARTICLE_FORCES] = emitter.runtime.gpuForceBuffer;
    call.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(parts.visibility.core.Res().Target(resname::DECAL_DEPTH));
    // 速度場の Texture3D を束縛し、Texture2D の null ディスクリプタが入るのを防ぐ。
    call.srvInputs[srv::VELOCITY_FIELD] = emitter.velocityField;
    call.uavBuffers[StructuredUavIndex(uav::GPU_PARTICLES)] = emitter.runtime.gpuParticleBuffer;
    // 粒子の容量を 64 で割って切り上げた数のグループを起動し、全粒子を処理する。
    call.dispatchX = (particleCapacity + SIMULATION_THREADS_PER_GROUP - 1u) / SIMULATION_THREADS_PER_GROUP;
    call.dispatchY = 1;
    call.dispatchZ = 1;
    // コンピュート呼び出しを提出する。その後、描画先が外れてしまうので、HDR バッファーへ戻す。
    parts.visibility.core.Commands().Dispatch(call, resources);
    // Dispatch が解除した描画先を復元し、後続の Draw を HDR に出す。
    parts.visibility.core.Commands().SetRenderTarget(parts.visibility.core.Res().Target(resname::HDR), resources);
}

/// @brief ビューごとに、粒子本体を動かさずソートキーと添字を並べ替える。
/// @return ソート用の結果バッファが必要だが存在しない場合は false。
bool PrepareGpuParticleOrder(const RenderParticleInput& emitter, int particleCapacity, const GeometryDrawParts& parts)
{
    // GPU 上で、粒子をカメラからの距離順に並べ替える関数。粒子のデータは動かさず、ソート用のバッファーに距離のキーと番号を並べ替える。
    // バイトニックソート (比較の組み合わせを段階ごとに固定する、GPU で並列に動かしやすいソート) を使う。ソートが不要なときは何もせず true。
    const auto& particles = parts.visibility.core.Owner<ParticleResources>();
    const uint32_t paddedCount = GetGpuParticleSortCapacity(emitter.settings.sortMode, particleCapacity, particles);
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

    auto& resources = parts.visibility.core.Resources();
    GpuParticleSortCB sortConstants{};
    sortConstants.cameraPos = parts.visibility.core.GetCamera().m_position;
    sortConstants.aliveCount = static_cast<uint32_t>(particleCapacity);
    sortConstants.paddedCount = paddedCount;
    sortConstants.backToFront = emitter.settings.sortMode == ParticleSortMode::BackToFront ? 1u : 0u;
    const uint32_t groupCount = paddedCount / PARTICLE_SORT_BLOCK;
    // ソートの 1 段階を実行する小さな関数 (ラムダ)。段の定数 (stageK / stageJ) を書いて、指定のシェーダーを起動する。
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
        parts.visibility.core.Commands().Dispatch(call, resources);
    };

    // まず、粒子ごとのソートキー (カメラまでの距離) を作る。
    dispatchSortStage(particles.particleGpuSortKeysCS, 0u, 0u, true);
    // 比較の幅 (stageWidth) を 2 倍ずつ広げ、各幅で、比較距離を半分ずつ縮めながら比較・交換する。
    for (uint32_t stageWidth = 2u;; stageWidth <<= 1) {
        for (uint32_t distance = stageWidth >> 1; distance > 0u; distance >>= 1) {
            if (distance <= PARTICLE_SORT_BLOCK / 2u) {
                // 比較対象が同じグループ内に収まったら、残った段をグループ共有メモリで処理する。
                dispatchSortStage(particles.particleGpuSortLocalCS, stageWidth, distance, false);
                break;
            }
            dispatchSortStage(particles.particleGpuSortStepCS, stageWidth, distance, false);
        }
        if (stageWidth == paddedCount) {
            break;
        }
    }
    parts.visibility.core.Commands().SetRenderTarget(parts.visibility.core.Res().Target(resname::HDR), resources);
    return true;
}

} // namespace

void TickGpuEmitter(const RenderParticleInput& emitter, ResourceHandle<TextureTag> sceneColor,
    const GeometryDrawParts& parts, RenderPassOutputs& out, bool drawVisible)
{
    // GPU エミッター 1 つを進めて描く関数。シミュレーション → 並べ替え → 描画の順に行う。drawVisible が false なら、粒子を進めるだけで描かない。
    const int particleCapacity = (std::max)(emitter.settings.maxParticles, 1);
    if (emitter.simulate) {
        DispatchGpuParticleSimulation(emitter, static_cast<uint32_t>(particleCapacity), parts);
    }

    if (!drawVisible) {
        return;
    }
    if (!PrepareGpuParticleOrder(emitter, particleCapacity, parts)) {
        return;
    }

    const int drawCount = (std::min)(emitter.drawCount, particleCapacity);
    const auto& particles = parts.visibility.core.Owner<ParticleResources>();
    const auto& trails = parts.visibility.core.Owner<TrailResources>();

    // メッシュパーティクル (インスタンス描画)
    // CPU 経路は粒子 1 個につき DrawCall 1 本だが、GPU では粒子データが既に
    // StructuredBuffer を参照し、予算内の粒子を 1 回のインスタンス描画で提出する。
    if (emitter.settings.meshParticle) {
        if (!particles.particleGpuMeshShader.IsValid() || !trails.meshTrailPSO.IsValid() || !emitter.meshVertices.IsValid() || !emitter.meshIndices.IsValid()) {
            return;
        }
        renderer::DrawCall meshDc;
        meshDc.vertexBuffer = emitter.meshVertices;
        meshDc.indexBuffer  = emitter.meshIndices;
        meshDc.indexCount   = emitter.meshIndexCount;
        meshDc.vertexCount  = emitter.meshVertexCount;
        meshDc.shader       = particles.particleGpuMeshShader;
        // ビルボード用 PSO は頂点レイアウトを持たない。メッシュ残像と同じ
        // (標準頂点レイアウト + ALPHA_BLEND + DEPTH_READ) を流用する。
        meshDc.pipelineState = trails.meshTrailPSO;
        meshDc.layer = renderer::RenderLayer::TRANSPARENT_LAYER;
        meshDc.constantBuffers[cb::CAMERA] = parts.visibility.core.Owner<CommonRenderResources>().frameCB;
        meshDc.constantBuffers[kParticleConstantSlot] = emitter.runtime.renderCB;
        meshDc.textures[srv::ALBEDO]  = emitter.runtime.texture;
        // t14
        meshDc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = emitter.runtime.gpuParticleBuffer;
        // t15 (ソート無効時は無効ハンドル)
        meshDc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = emitter.runtime.gpuSortBuffer;
        meshDc.instanceCount = static_cast<uint32_t>(drawCount);
        SubmitCounted(parts.visibility.core, out, meshDc);
        return;
    }

    // SV_VertexID ベース描画: 頂点バッファなし、VS が `StructuredBuffer<GpuParticle>` を t14 で読む。
    // .mat がシェーダーを指していれば CPU 経路と同じようにそれで描く。
    // 頂点バッファを持たないので、差すシェーダーは `#define FBZZ_PARTICLE_GPU` 付きで
    // ParticleMaterial.hlsli を include していること (CPU 用を差すと何も出ない)。
    const auto gpuShader = emitter.runtime.customShader.IsValid()
        ? emitter.runtime.customShader
        : particles.particleGpuShader;
    const auto gpuPSO = SelectParticlePSO(emitter, particles.particleGpuPSO, particles.particleGpuAlphaPSO,
                                          particles.particleGpuPremultipliedPSO);
    if (!gpuShader.IsValid() || !gpuPSO.IsValid() || !emitter.runtime.texture.IsValid()) {
        return;
    }

    const ParticleViewDraws::Gpu record{
        ReadParticleBindings(emitter), emitter.runtime.gpuParticleBuffer, emitter.runtime.gpuSortBuffer, drawCount,
    };
    auto draw = MakeGpuParticleBillboardDraw(record, parts.visibility.core, gpuShader, gpuPSO);
    BindParticleColorInputs(draw, emitter, sceneColor, parts);
    SubmitCounted(parts.visibility.core, out, draw);
    parts.visibility.core.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS).gpu.push_back(record);
}

} // namespace particle_draw
} // namespace fbzz::renderer
