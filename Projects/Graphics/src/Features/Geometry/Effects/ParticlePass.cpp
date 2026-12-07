/// @file    ParticlePass.cpp
/// @brief   パーティクルの CPU シミュレーション・GPU ディスパッチ・描画。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/Effects/RibbonGeometry.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleBillboards.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleColorSpace.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawStats.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/TrailConstantsCB.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <bit>
#include <limits>
#include <numeric>
#include <vector>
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

namespace {
constexpr uint32_t BILLBOARD_TRIANGLE_VERTICES = 6u;

void BindParticleLighting(renderer::DrawCall& dc, const RenderParticleInput& emitter, RenderPassContext& ctx)
{
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    dc.constantBuffers[cb::LIGHT] = h.lightCB;
    dc.textures[srv::PARTICLE_NEGATIVE]        = emitter.runtime.sixWayNegativeTexture;
    dc.textures[kParticleSixWayAlbedoColorSlot] = emitter.runtime.sixWayAlbedoColorTexture;
    dc.textures[kParticleSixWayEmissionColorSlot] = emitter.runtime.sixWayEmissionColorTexture;
    // b8 + t16: 空の照度 (IBL)。iblIntensity が 0 なら PS は読まずに ambientColor を使う。
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    dc.textures[srv::IBL_IRRADIANCE]       = h.iblIrradiance;
    // b13 + t23: フロクセル霧。粒子の奥行きの霧を逆算するのに使う (無効なら froxelGridZ = 0 で素通り)。
    if (h.froxelFogCB.IsValid()) {
        dc.constantBuffers[cb::FROXEL_FOG] = h.froxelFogCB;
        if (h.froxelIntegrated.IsValid()) {
            dc.textures[srv::FROXEL_FOG] = h.froxelIntegrated;
        }
    }
    if (!emitter.runtime.material.punctualLighting) {
        return;
    }
    if (ctx.Lighting().clusterLightMode != ClusterLightMode::Legacy) {
        dc.constantBuffers[cb::CLUSTER] = h.clusterCB;
        // t29
        dc.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = h.punctualLightBuffer;
        if (UsesClusterLightIndices(ctx.Lighting().clusterLightMode)) {
            // t30
            dc.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)]   = h.clusterIndexBuffer;
        }
    }
    if (h.punctualShadowCB.IsValid()) {
        dc.constantBuffers[cb::PUNCTUAL_SHADOW] = h.punctualShadowCB;
        dc.textures[srv::PUNCTUAL_SHADOW]        = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        dc.textures[srv::LIGHT_COOKIE]        = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
}

bool PrepareParticleSelfShadowTarget(RenderPassContext& ctx, bool& inoutClearedThisPass)
{
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    if (!h.particleSelfShadowShader.IsValid()) {
        return false;
    }
    if (!h.particleSelfShadowRT.IsValid() || !h.particleSelfShadowFrameCB.IsValid()) {
        return false;
    }

    if (!inoutClearedThisPass) {
        ctx.renderer.SetRenderTarget(h.particleSelfShadowRT, resources);
        // 密度 0 でクリア。alpha=1 は積算へ影響しないが、他所で読み違えないよう明示する。
        ctx.renderer.Clear({ 0.0f, 0.0f, 0.0f, 1.0f });
        ctx.renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);

        // b0 を光源視点へ差し替える CB。VS が view の列 0/1 から右/上を取るので、
        // これだけでビルボードが光源へ正対する (シャドウマップと同じ扱いになる)。
        PerFrameCB lightFrame{};
        lightFrame.view = ctx.Lighting().lightView;
        lightFrame.viewProjection = ctx.Lighting().lightVP;
        lightFrame.cameraPos = ctx.Lighting().lightEyePos;
        lightFrame.nearZ = 1.0f;
        lightFrame.farZ = 1000.0f;
        resources.Update(h.particleSelfShadowFrameCB, &lightFrame, sizeof(lightFrame));
        inoutClearedThisPass = true;
    }
    return true;
}

ParticleViewDraws::Bindings ReadParticleBindings(const RenderParticleInput& emitter)
{
    return {emitter.runtime.renderCB, emitter.runtime.texture, emitter.runtime.motionVectorTexture};
}

void BindParticleInputs(DrawCall& draw, const ParticleViewDraws::Bindings& bindings, const RenderPassHandles& handles)
{
    draw.constantBuffers[cb::CAMERA] = handles.frameCB;
    draw.constantBuffers[kParticleConstantSlot] = bindings.renderCB;
    draw.textures[srv::ALBEDO] = bindings.texture;
}

DrawCall MakeParticleBillboardDraw(const ParticleViewDraws::Billboard& record, const RenderPassHandles& handles,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
{
    DrawCall draw;
    if (record.instances.IsValid()) {
        draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = record.instances;
    } else {
        draw.vertexBuffer = record.vertexBuffer;
    }
    draw.indexBuffer = handles.particleIB;
    draw.indexCount = static_cast<uint32_t>(record.quadCount) * BILLBOARD_TRIANGLE_VERTICES;
    draw.shader = shader;
    draw.pipelineState = pipelineState;
    BindParticleInputs(draw, record.bindings, handles);
    return draw;
}

DrawCall MakeGpuParticleBillboardDraw(const ParticleViewDraws::Gpu& record, const RenderPassHandles& handles,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
{
    DrawCall draw;
    draw.shader = shader;
    draw.pipelineState = pipelineState;
    draw.vertexCount = static_cast<uint32_t>(record.drawCount) * BILLBOARD_TRIANGLE_VERTICES;
    draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = record.particleBuffer;
    draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = record.sortBuffer;
    BindParticleInputs(draw, record.bindings, handles);
    return draw;
}

void BindParticleColorInputs(DrawCall& draw, const RenderParticleInput& emitter,
    ResourceHandle<TextureTag> sceneColor, RenderPassContext& context)
{
    const auto& runtime = emitter.runtime;
    auto& resources = context.resources;
    draw.constantBuffers[cb::MATERIAL] = runtime.materialParamsCB;
    draw.constantBuffers[cb::SHADOW] = context.handles.shadowCB;
    draw.textures[srv::NORMAL] = runtime.distortionTexture;
    draw.textures[srv::PARTICLE_SCENE_COLOR] = sceneColor;
    draw.textures[srv::PARTICLE_MOTION] = runtime.motionVectorTexture;
    draw.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(context.Res().Target(resname::DECAL_DEPTH));
    draw.textures[srv::SHADOW] = resources.RenderTargets().GetDepthTexture(context.Res().Target(resname::SHADOW_MAP));
    BindParticleLighting(draw, emitter, context);
}

bool HasCurrentParticleDraws(const RenderPassContext& ctx)
{
    const auto& draws = ctx.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    return ctx.renderInputs && draws.snapshot.lock() == ctx.renderInputs
        && draws.frame == ctx.resources.Lifetime().FrameStamp()
        && draws.resourceEpoch.IsCurrent(ctx.resources);
}

void ReplayParticleReactiveDraws(RenderPassContext& context,
    ResourceHandle<ShaderTag> cpuShader, ResourceHandle<ShaderTag> gpuShader)
{
    if (!HasCurrentParticleDraws(context)) {
        return;
    }
    const auto& handles = context.handles;
    const auto instanceShader = context.resources.Lifetime().AcquireOwnedSystem<ParticleResources>().particleCpuInstanceReactiveShader;
    const auto sceneDepth = context.resources.RenderTargets().GetDepthTexture(context.Res().Target(resname::DECAL_DEPTH));
    const auto submitMask = [&](DrawCall draw, const ParticleViewDraws::Bindings& bindings) {
        draw.textures[srv::PARTICLE_MOTION] = bindings.motionVectorTexture;
        draw.textures[srv::DEPTH] = sceneDepth;
        context.renderer.Submit(draw, context.resources);
    };

    // 本番描画と同じ形を加算し、重なった粒子ほどマスクを濃くする。
    const auto& draws = context.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    for (const auto& record : draws.billboards) {
        const auto shader = record.instances.IsValid() ? instanceShader : cpuShader;
        if (!shader.IsValid()) {
            continue;
        }
        submitMask(MakeParticleBillboardDraw(record, handles, shader, handles.particlePSO), record.bindings);
    }
    if (!gpuShader.IsValid() || !handles.particleGpuPSO.IsValid()) {
        return;
    }
    for (const auto& record : draws.gpu) {
        if (!record.particleBuffer.IsValid() || record.drawCount <= 0) {
            continue;
        }
        submitMask(MakeGpuParticleBillboardDraw(record, handles, gpuShader, handles.particleGpuPSO), record.bindings);
    }
}

/// @brief 1 エミッターぶんの密度を光源側 RT へ積む。
/// @brief 呼ぶ位置が重要: 頂点バッファをアップロードした直後、本番描画の前
/// @brief (密度は「実際に描くのと同じ形」で測らないと意味がない)。
/// @brief 光源行列は専用 CB から渡す。h.frameCB を書き換えると後続の全パスへ漏れる。
/// @brief 自己影に含まれるのは「自分自身 + 先に処理されたエミッター」まで。単一エミッターの
/// @brief 煙・雲では完全に正しく、重ねた場合だけ順序依存が残る (完全にすると粒子数ぶんの
/// @brief メモリを二重に持つことになるのでこの近似を採る)。
void AccumulateParticleSelfShadowDensity(const RenderParticleInput& emitter, int quadCount,
                                         renderer::ResourceHandle<renderer::BufferTag> vertexBuffer,
                                         RenderPassContext& ctx)
{
    auto& resources = ctx.resources;
    auto& renderer = ctx.renderer;
    auto& h = ctx.handles;
    if (quadCount <= 0 || !emitter.runtime.texture.IsValid()
        || !vertexBuffer.IsValid() || !h.particleIB.IsValid() || !h.particlePSO.IsValid()) {
        return;
    }

    renderer.SetRenderTarget(h.particleSelfShadowRT, resources);
    renderer::DrawCall dc;
    dc.vertexBuffer = vertexBuffer;
    dc.indexBuffer  = h.particleIB;
    dc.indexCount   = static_cast<uint32_t>(quadCount) * BILLBOARD_TRIANGLE_VERTICES;
    dc.shader       = h.particleSelfShadowShader;
    // ADDITIVE + DEPTH_READ。光源側 RT に深度は無いので比較も書き込みも起きない。
    dc.pipelineState = h.particlePSO;
    dc.constantBuffers[cb::CAMERA] = h.particleSelfShadowFrameCB;
    dc.constantBuffers[kParticleConstantSlot] = emitter.runtime.renderCB;
    dc.textures[srv::ALBEDO]  = emitter.runtime.texture;
    renderer.Submit(dc, resources);
    // 本番描画へ戻す。呼び出し側が続けて HDR RT へ描くため、ここで必ず張り直す。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
}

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

    const int historyPoints = std::clamp(emitter.settings.trail.trailPointCount, 1, kMaxParticleTrailPoints);
    // 帯 1 本 = 本体 + 履歴点。線分は historyPoints 本で、各線分が 6 頂点。
    const int segmentsPerParticle = historyPoints;
    // 帯は粒子 1 つあたり数十頂点になる。上限を切らないと、粒子数を上げた瞬間に
    // 頂点バッファが数十 MB へ膨れる。切った先は「尾が付かない粒子」として静かに落とす。
    constexpr int kMaxRibbonParticles = 2048;
    const int ribbonParticles = static_cast<int>((std::min)(particles.Size(), static_cast<std::size_t>(kMaxRibbonParticles)));
    if (ribbonParticles <= 0 || segmentsPerParticle <= 0) {
        return;
    }

    const std::uint32_t neededVertices =
        static_cast<std::uint32_t>(ribbonParticles) * static_cast<std::uint32_t>(segmentsPerParticle) * 6u;
    auto ribbonCB = emitter.runtime.trailRibbonCB;
    if (!ribbonCB.IsValid()) {
        ribbonCB = resources.Buffers().CreateConstant(sizeof(TrailCB));
    }
    if (!ribbonCB.IsValid()) {
        return;
    }

    const math::Vector3 cameraPos = ctx.camera.m_position;

    static std::vector<TrailVertex> vertices;
    vertices.clear();
    vertices.reserve(neededVertices);
    // 履歴点を毎回組み直すためのスクラッチ。粒子ごとに確保し直さない。
    static std::vector<math::Vector3> polyline;
    static std::vector<math::Vector3> normals;

    for (int index = 0; index < ribbonParticles; ++index) {
        const Particle& particle = particles[static_cast<std::size_t>(index)];
        const int used = (std::min)(static_cast<int>(particle.trailCount), historyPoints);
        // 線分を張るには最低 2 点要る。履歴が溜まる前の粒子は帯を持たない。
        if (used < 1) {
            continue;
        }

        polyline.clear();
        polyline.push_back(particle.position);
        for (int point = 0; point < used; ++point) {
            const math::Vector3& raw = particle.trailPoints[static_cast<std::size_t>(point)];
            polyline.push_back(raw);
        }
        if (polyline.size() < 2) {
            continue;
        }

        // 各点の幅方向。マイター接合そのものは Trail ノードと共通で、粒子リボンは
        // 幅方向を常にカメラ正対で決める。
        BuildRibbonMiterNormals(polyline,
            [&](const math::Vector3& direction, const math::Vector3& point) {
                return ComputeCameraFacingRibbonNormal(direction, cameraPos, point);
            },
            normals);

        // 幅。trailRibbonWidth が 0 以下なら粒子サイズを流用する。
        const float baseWidth = emitter.settings.trail.trailRibbonWidth > 0.0f
            ? emitter.settings.trail.trailRibbonWidth : particle.size;
        const float tailDenominator = static_cast<float>(polyline.size() - 1u);
        for (std::size_t segment = 0; segment + 1u < polyline.size(); ++segment) {
            // age は 1 = 粒子本体側 (新しい) / 0 = 尾の先端 (古い)。Trail.hlsl が
            // colorEnd → colorStart の補間に使う。
            const float age0 = 1.0f - static_cast<float>(segment) / tailDenominator;
            const float age1 = 1.0f - static_cast<float>(segment + 1u) / tailDenominator;
            const float half0 = baseWidth
                * math::Lerp(emitter.settings.trail.trailWidthScale, 1.0f, age0) * 0.5f;
            const float half1 = baseWidth
                * math::Lerp(emitter.settings.trail.trailWidthScale, 1.0f, age1) * 0.5f;
            const float u0 = static_cast<float>(segment) / tailDenominator;
            const float u1 = static_cast<float>(segment + 1u) / tailDenominator;

            const TrailVertex topLeft{ polyline[segment] + normals[segment] * half0, age0, 0.0f, u0 };
            const TrailVertex bottomLeft{ polyline[segment] - normals[segment] * half0, age0, 1.0f, u0 };
            const TrailVertex topRight{ polyline[segment + 1u] + normals[segment + 1u] * half1, age1, 0.0f, u1 };
            const TrailVertex bottomRight{ polyline[segment + 1u] - normals[segment + 1u] * half1, age1, 1.0f, u1 };
            vertices.insert(vertices.end(),
                { topLeft, topRight, bottomLeft, bottomLeft, topRight, bottomRight });
        }
    }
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

/// @brief blendMode から PSO を選ぶ。CPU/GPU 双方の描画経路で同じ判定を使う
/// @brief (散らすと「CPU では正しいが GPU では加算のまま」という差が生まれる)。
/// @brief distortion は背景色を差し替えるので、加算では画が破綻する。アルファへ倒す。
renderer::ResourceHandle<renderer::PipelineStateTag> SelectParticlePSO(
    const RenderParticleInput& emitter,
    renderer::ResourceHandle<renderer::PipelineStateTag> additivePSO,
    renderer::ResourceHandle<renderer::PipelineStateTag> alphaPSO,
    renderer::ResourceHandle<renderer::PipelineStateTag> premultipliedPSO)
{
    if (emitter.runtime.material.distortion) {
        return alphaPSO;
    }
    switch (emitter.runtime.resolvedBlend) {
    case ParticleBlendMode::Alpha:         return alphaPSO;
    case ParticleBlendMode::Premultiplied: return premultipliedPSO;
    case ParticleBlendMode::Additive:
    default:                               return additivePSO;
    }
}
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
    ctx.renderer.Dispatch(call, resources);
    // Dispatch が解除した描画先を復元し、後続の Draw を HDR に出す。
    ctx.renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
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
        ctx.renderer.Dispatch(call, resources);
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
    ctx.renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    return true;
}

void TickGpuEmitter(const RenderParticleInput& emitter, ResourceHandle<TextureTag> sceneColor,
    RenderPassContext& ctx, bool drawVisible = true)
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

struct ParticlePassScratch {
    std::vector<std::size_t> order; ///< 現ビューで並べ替えた粒子の添字。
    std::vector<float> distanceSquared; ///< 粒子の元の添字ごとのカメラ距離の二乗 [m²]。
    std::vector<ParticleVertex> vertices; ///< 現エミッターの頂点。GPU へ転送後は次のエミッターで再利用する。
    std::vector<ParticleBillboardInstance> instances; ///< 同じ順で板 1 枚を 1 レコードにまとめる書き込み先。
    ResourceHandle<TextureTag> sceneColor; ///< 歪みシェーダーへ渡す直近の HDR 退避画像。
    int recaptureCount = 0; ///< 最初の退避後に HDR を取り直した回数。
    bool selfShadowCleared = false; ///< このパスで自己影の密度 RT をクリアしたか。
};

ResourceHandle<TextureTag> CaptureParticleSceneColor(RenderPassContext& context)
{
    auto& handles = context.handles;
    if (!handles.particleSceneColorRT) {
        return {};
    }
    auto& resources = context.resources;
    auto& target = *handles.particleSceneColorRT;
    auto& shader = resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().copyColorShader;
    if (!resources.Get(shader)) {
        shader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    }
    (void)target.Ensure(resources, context.width, context.height, 1);
    if (!target.IsValid() || !shader.IsValid()) {
        return {};
    }

    const auto hdrTarget = context.Res().Target(resname::HDR);
    context.renderer.SetRenderTarget(target, resources);
    DrawCall copy;
    copy.shader = shader;
    copy.pipelineState = handles.postprocPSO;
    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3u;
    copy.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    copy.textures[srv::PARTICLE_SCENE_COLOR] = resources.RenderTargets().GetColorTexture(hdrTarget, 0);
    context.renderer.Submit(copy, resources);
    context.renderer.SetRenderTarget(hdrTarget, resources);
    return resources.RenderTargets().GetColorTexture(target, 0);
}

void RecaptureDistortionSource(const RenderParticleInput& emitter, RenderPassContext& context, ParticlePassScratch& scratch)
{
    // 屈折元は描画直前までの HDR。全画面コピーの回数を制限して描画負荷を抑える。
    constexpr int MAX_DISTORTION_RECAPTURES = 3;
    if (!emitter.runtime.material.distortion || scratch.recaptureCount >= MAX_DISTORTION_RECAPTURES) {
        return;
    }
    ++scratch.recaptureCount;
    scratch.sceneColor = CaptureParticleSceneColor(context);
}

ParticleDrawRange SelectParticleDrawRange(
    const RenderParticleInput& emitter, const math::Vector3& cameraPosition, ParticlePassScratch& scratch)
{
    const std::span<const Particle> particles = emitter.runtime.particles;
    const auto count = (std::min)(static_cast<std::size_t>(emitter.drawCount), particles.size());
    if (count == 0 || emitter.settings.sortMode != ParticleSortMode::BackToFront || particles.size() <= 1) {
        return {particles.first(count), {}};
    }

    // 予算を適用する前に、このカメラから見た全候補の描画順を求める。
    auto& order = scratch.order;
    auto& distanceSquared = scratch.distanceSquared;
    order.resize(particles.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    distanceSquared.resize(particles.size());
    std::transform(particles.begin(), particles.end(), distanceSquared.begin(),
        [cameraPosition](const Particle& particle) { return (particle.position - cameraPosition).LengthSq(); });
    std::sort(order.begin(), order.end(), [&distanceSquared](std::size_t left, std::size_t right) {
        return distanceSquared[left] > distanceSquared[right];
    });
    return {particles, std::span<const std::size_t>{order}.first(count)};
}

/// @brief 描画順の板のデータを、色と後続パスが参照するバッファへ 1 回だけ転送する。
/// @return 資源の確保に失敗した場合は空の描画記録。
ParticleViewDraws::Billboard UploadCpuParticleBillboards(RenderPassContext& context,
    const RenderParticleInput& emitter, ParticleDrawRange particles, const math::Vector4& trailTint,
    ParticlePassScratch& scratch)
{
    auto& resources = context.resources;
    auto& particleOwner = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    const auto& trail = emitter.settings.trail;
    ParticleViewDraws::Billboard record{.bindings = ReadParticleBindings(emitter)};
    const bool canDrawInstances = !emitter.runtime.customShader.IsValid()
        && emitter.runtime.material.selfShadowStrength <= 0.0f
        && particleOwner.particleCpuInstanceShader.IsValid() && particleOwner.particleCpuInstanceReactiveShader.IsValid()
        && (!context.settings.particleOverdrawView || particleOwner.particleCpuInstanceOverdrawShader.IsValid());
    if (canDrawInstances) {
        auto& instances = scratch.instances;
        record.quadCount = BuildParticleBillboardInstances(particles, trail, trailTint, instances);
        constexpr auto STRIDE = static_cast<uint32_t>(sizeof(ParticleBillboardInstance));
        record.instances = particleOwner.particleCpuInstancePool.Acquire(resources, instances.size(), STRIDE);
        if (record.instances.IsValid()) {
            resources.Update(record.instances, instances.data(), static_cast<uint32_t>(instances.size() * STRIDE));
            return record;
        }
    }

    // カスタム頂点や光源視点の密度描画は既存レイアウトを使う。レコード用の資源を借りられない場合もここへ戻る。
    auto& vertices = scratch.vertices;
    record.quadCount = BuildParticleBillboards(particles, trail, trailTint, vertices);
    constexpr auto STRIDE = static_cast<uint32_t>(sizeof(ParticleVertex));
    record.vertexBuffer = particleOwner.particleVertexPool.Acquire(resources, vertices.size(), STRIDE);
    if (!record.vertexBuffer.IsValid()) {
        return {};
    }
    resources.Update(record.vertexBuffer, vertices.data(), static_cast<uint32_t>(vertices.size() * STRIDE));
    return record;
}

void DrawCpuParticleEmitter(const RenderParticleInput& emitter, RenderPassContext& context, ParticlePassScratch& scratch)
{
    const ParticleDrawRange particles = SelectParticleDrawRange(emitter, context.camera.m_position, scratch);
    if (particles.Size() == 0) {
        return;
    }

    const auto& handles = context.handles;
    const auto pipelineState = SelectParticlePSO(
        emitter, handles.particlePSO, handles.particleAlphaPSO, handles.particlePremultipliedPSO);
    if (!pipelineState.IsValid() || !emitter.runtime.texture.IsValid()) {
        return;
    }

    const auto& trail = emitter.settings.trail;
    const bool ribbonTrail = trail.trailEnabled && trail.trailRibbon;
    const auto trailTint = trail.trailEnabled && !ribbonTrail
        ? ParticleSrgbToLinear(trail.trailColorTint) : trail.trailColorTint;
    const auto record = UploadCpuParticleBillboards(context, emitter, particles, trailTint, scratch);
    if (record.quadCount == 0) {
        return;
    }

    // 自己影には、色パスへ渡すのと同じ頂点を光源から描き直して使う。
    RecaptureDistortionSource(emitter, context, scratch);
    const bool selfShadowReady = emitter.runtime.material.selfShadowStrength > 0.0f
        && PrepareParticleSelfShadowTarget(context, scratch.selfShadowCleared);
    if (selfShadowReady) {
        AccumulateParticleSelfShadowDensity(emitter, record.quadCount, record.vertexBuffer, context);
    }

    auto shader = emitter.runtime.customShader.IsValid() ? emitter.runtime.customShader : handles.particleShader;
    if (record.instances.IsValid()) {
        shader = context.resources.Lifetime().AcquireOwnedSystem<ParticleResources>().particleCpuInstanceShader;
    }
    auto draw = MakeParticleBillboardDraw(record, handles, shader, pipelineState);
    BindParticleColorInputs(draw, emitter, scratch.sceneColor, context);
    if (selfShadowReady) {
        draw.textures[srv::PARTICLE_DENSITY] = context.resources.RenderTargets().GetColorTexture(handles.particleSelfShadowRT, 0);
    }
    SubmitCounted(context, draw);
    context.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS).billboards.push_back(record);

    // 面積の大きな帯は本体の後に合成する。
    if (ribbonTrail) {
        DrawParticleTrailRibbons(emitter, particles, context);
    }
}

void DrawParticleEmitter(const RenderParticleInput& emitter, RenderPassContext& context, ParticlePassScratch& scratch)
{
    constexpr auto LAYER_MASK_BITS = std::numeric_limits<uint32_t>::digits;
    if (emitter.layer >= LAYER_MASK_BITS || (context.cullingMask & (uint32_t{1} << emitter.layer)) == 0) {
        return;
    }
    if (emitter.drawCount <= 0) {
        if (emitter.gpu && emitter.simulate) {
            TickGpuEmitter(emitter, {}, context, false);
        }
        return;
    }

    ++context.statsTotalObjects;
    const float boundsRadius = emitter.boundsRadius > 0.0f
        ? emitter.boundsRadius + (std::max)(context.cullingBoundsPadding, 0.0f) : 0.0f;
    if (IsViewOccluded(context, emitter.boundsCenter, boundsRadius)) {
        ++context.statsOcclusionCulled;
        ++context.statsParticleCulled;
        if (emitter.gpu) {
            TickGpuEmitter(emitter, {}, context, false);
        }
        return;
    }

    auto constants = emitter.constants;
    constants.screenWidth = static_cast<float>(context.width);
    constants.screenHeight = static_cast<float>(context.height);
    context.resources.Update(emitter.runtime.renderCB, &constants, sizeof(constants));

    if (emitter.gpu) {
        RecaptureDistortionSource(emitter, context, scratch);
        TickGpuEmitter(emitter, scratch.sceneColor, context);
        return;
    }
    DrawCpuParticleEmitter(emitter, context, scratch);
}

ParticleOverdrawStats ReadParticleOverdrawStats(RenderPassContext& context, ResourceHandle<RenderTargetTag> target)
{
    std::vector<float> counts;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (!context.renderer.CaptureRenderTargetToLinearRGBA(target, context.resources, counts, width, height)) {
        return {};
    }
    if (width == 0 || height == 0) {
        return {};
    }

    // 計数シェーダーは粒子が重なるたびに RGBA の R へ 1.0 を加える。
    constexpr std::size_t CHANNELS_PER_PIXEL = 4;
    constexpr float COVERED_LAYERS = 0.5f;
    constexpr float HEAVY_LAYERS = 5.0f;
    const auto pixelCount = static_cast<std::size_t>(width) * height;
    double layerSum = 0.0;
    std::size_t coveredCount = 0;
    std::size_t heavyCount = 0;
    float maxLayers = 0.0f;
    for (std::size_t index = 0; index < pixelCount; ++index) {
        const float layers = counts[index * CHANNELS_PER_PIXEL];
        if (layers < COVERED_LAYERS) {
            continue;
        }
        ++coveredCount;
        layerSum += layers;
        if (layers >= HEAVY_LAYERS) {
            ++heavyCount;
        }
        maxLayers = (std::max)(maxLayers, layers);
    }

    const auto pixels = static_cast<double>(pixelCount);
    ParticleOverdrawStats stats{};
    stats.valid = true;
    stats.frame = context.frameStamp;
    stats.coveredRatio = static_cast<float>(static_cast<double>(coveredCount) / pixels);
    stats.meanLayers = coveredCount > 0
        ? static_cast<float>(layerSum / static_cast<double>(coveredCount)) : 0.0f;
    stats.maxLayers = maxLayers;
    stats.heavyRatio = static_cast<float>(static_cast<double>(heavyCount) / pixels);
    stats.overdrawFactor = static_cast<float>(layerSum / pixels);
    return stats;
}

} // namespace

void ExecuteParticlePass(RenderPassContext& context)
{
    auto& draws = context.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    draws.billboards.clear();
    draws.gpu.clear();
    const auto snapshot = context.renderInputs;
    draws.snapshot = snapshot;
    draws.frame = context.resources.Lifetime().FrameStamp();
    draws.resourceEpoch = context.resources.Lifetime().CurrentEpoch();
    if (!snapshot || !context.handles.particleShader.IsValid() || !context.handles.particleIB.IsValid()) {
        return;
    }

    const auto& emitters = snapshot->View().particles;
    ParticlePassScratch scratch;
    const bool needsSceneColor = std::any_of(emitters.begin(), emitters.end(), [](const auto& emitter) {
        return emitter.drawCount > 0 && emitter.runtime.material.distortion;
    });
    if (needsSceneColor) {
        scratch.sceneColor = CaptureParticleSceneColor(context);
    }

    // 現カメラでも順序が正しければ直接描く。別カメラで再生するときも同順位の入力順は保つ。
    const auto cameraPosition = context.camera.m_position;
    const auto emitterBefore = [cameraPosition](const RenderParticleInput& left, const RenderParticleInput& right) {
        if (left.priority != right.priority) {
            return left.priority < right.priority;
        }
        return (left.position - cameraPosition).LengthSq() > (right.position - cameraPosition).LengthSq();
    };
    if (std::is_sorted(emitters.begin(), emitters.end(), emitterBefore)) {
        for (const auto& emitter : emitters) {
            DrawParticleEmitter(emitter, context, scratch);
        }
        return;
    }

    std::vector<const RenderParticleInput*> order;
    order.reserve(emitters.size());
    for (const auto& emitter : emitters) {
        order.push_back(&emitter);
    }
    std::stable_sort(order.begin(), order.end(), [&](const auto* left, const auto* right) {
        return emitterBefore(*left, *right);
    });
    for (const auto* emitter : order) {
        DrawParticleEmitter(*emitter, context, scratch);
    }
}

void ExecuteParticleReactivePass(RenderPassContext& ctx)
{
    auto& renderer = ctx.renderer;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    h.particleReactiveValid = false;
    if (h.particleReactiveRT == nullptr || !h.particleIB.IsValid()) {
        return;
    }

    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    auto& cpuShader = particles.particleReactiveShader;
    auto& gpuShader = particles.particleReactiveGpuShader;
    if (!resources.Get(cpuShader)) {
        cpuShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactive.hlsl");
    }
    if (!resources.Get(gpuShader)) {
        gpuShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactiveGPU.hlsl");
    }
    if (!cpuShader.IsValid()) {
        return;
    }
    renderer::SizedRenderTarget& reactiveRT = *h.particleReactiveRT;
    (void)reactiveRT.Ensure(resources, ctx.width, ctx.height, 1);
    if (!reactiveRT.IsValid()) {
        return;
    }

    renderer.SetRenderTarget(reactiveRT, resources);
    renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    ReplayParticleReactiveDraws(ctx, cpuShader, gpuShader);
    // DX12 は別の RT へ切り替えたときに初めて、この RT を読み取り状態へ戻す。TAA はその状態を前提に読む。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    h.particleReactiveValid = true;
}

void ExecuteParticleOverdrawPass(RenderPassContext& ctx)
{
    if (!ctx.settings.particleOverdrawView) {
        return;
    }

    auto& renderer = ctx.renderer;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    if (!h.particleIB.IsValid()) {
        return;
    }

    // 計数 RT とシェーダーは診断を有効にしたときだけ作る。
    // デバイスロストや再初期化のあとの作り直しは SizedRenderTarget が世代の印で判断する。
    // 計数先はビューが持つ (理由は `VfxPassHandles::particleOverdrawRT` のコメント参照)。
    if (!h.particleOverdrawRT) {
        return;
    }
    renderer::SizedRenderTarget& overdrawRT = *h.particleOverdrawRT;
    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    auto& countShader = particles.particleOverdrawShader;
    auto& heatmapShader = particles.particleHeatmapShader;
    if (!resources.Get(countShader)) {
        countShader = resources.Shaders().Load("Assets/Shaders/Debug/ParticleOverdraw.hlsl");
    }
    if (!resources.Get(heatmapShader)) {
        heatmapShader = resources.Shaders().Load("Assets/Shaders/Debug/OverdrawHeatmap.hlsl");
    }
    if (!countShader.IsValid() || !heatmapShader.IsValid()) {
        return;
    }
    (void)overdrawRT.Ensure(resources, ctx.width, ctx.height, 1);
    if (!overdrawRT.IsValid()) {
        return;
    }

    // 計数: 黒でクリアし、パーティクルを 1 枚あたり R+1 で積む。
    renderer.SetRenderTarget(overdrawRT, resources);
    renderer.Clear({ 0.0f, 0.0f, 0.0f, 1.0f });

    // Particle パスが本番描画に使ったバッファとクワッド数をそのまま数え直す
    // (作り直すと「実際に描いた形」とずれて測る意味がなくなる)。
    // GPU シミュレーションとメッシュパーティクルは対象外。
    const auto billboardDraws = HasCurrentParticleDraws(ctx)
        ? std::span<const ParticleViewDraws::Billboard>{ctx.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS).billboards}
        : std::span<const ParticleViewDraws::Billboard>{};
    for (const auto& record : billboardDraws) {
        const auto shader = record.instances.IsValid() ? particles.particleCpuInstanceOverdrawShader : countShader;
        if (!shader.IsValid()) {
            continue;
        }

        const auto draw = MakeParticleBillboardDraw(record, h, shader, h.particlePSO);
        renderer.Submit(draw, resources);
    }

    // ヒートマップ化して HDR へ上書きする。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);

    // 要求があったフレームだけ、計数先を描画ターゲットから外して GPU から読み戻す。
    if (ctx.settings.particleOverdrawReadback) {
        SetLastParticleOverdrawStats(ReadParticleOverdrawStats(ctx, overdrawRT));
    }

    renderer::DrawCall heatmap;
    heatmap.shader = heatmapShader;
    // Alpha Blendではlayers=0の透明ピクセルに元のモデル描画を残せる。
    // 計数対象はParticleのままなので、モデル自身をOverdraw枚数へ加算はしない。
    heatmap.pipelineState = ctx.settings.particleOverdrawIncludeModels
        ? h.volumetricCloudPSO : h.postprocPSO;
    heatmap.vertexCount = 3;
    heatmap.textures[srv::OVERDRAW] = resources.RenderTargets().GetColorTexture(overdrawRT, 0);
    renderer.Submit(heatmap, resources);
}


namespace {
/// @brief SizedRenderTarget::Ensure(..., 1) が作る描画先 (RGBA16F・深度付き・色面 1) と同じ構成。
/// @note 粒子の屈折元・反応マスク・重なり計数の描画先は、初回フレームでは Execute の中で初めて作られる。
PipelineTargetLayout DefaultColorTargetLayout()
{
    return PipelineTargetLayout::FromDesc(RenderTargetDesc{});
}
} // namespace

void ParticlePass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.renderInputs || ctx.renderInputs->View().particles.empty()) {
        return;
    }
    const auto& h = ctx.handles;
    auto& particles = ctx.resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    const auto request = [&](ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) {
        if (hdr.IsValid()) {
            RequestDrawPipeline(sink, shader, state, hdr);
        }
    };
    constexpr auto LAYER_MASK_BITS = std::numeric_limits<uint32_t>::digits;
    bool distortion = false;
    for (const auto& emitter : ctx.renderInputs->View().particles) {
        if (emitter.layer >= LAYER_MASK_BITS || (ctx.cullingMask & (uint32_t{1} << emitter.layer)) == 0
            || emitter.drawCount <= 0) {
            continue;
        }
        distortion = distortion || emitter.runtime.material.distortion;
        const auto& custom = emitter.runtime.customShader;
        if (emitter.gpu) {
            if (emitter.settings.meshParticle) {
                request(h.particleGpuMeshShader, h.meshTrailPSO);
                continue;
            }
            request(custom.IsValid() ? custom : h.particleGpuShader,
                    SelectParticlePSO(emitter, h.particleGpuPSO, h.particleGpuAlphaPSO, h.particleGpuPremultipliedPSO));
            continue;
        }
        const auto state = SelectParticlePSO(emitter, h.particlePSO, h.particleAlphaPSO, h.particlePremultipliedPSO);
        request(custom.IsValid() ? custom : h.particleShader, state);
        // インスタンス描画用のレコードを借りられたときだけ使う専用シェーダー。借りられなければ頂点バッファの描画へ戻る。
        if (!custom.IsValid() && emitter.runtime.material.selfShadowStrength <= 0.0f) {
            request(particles.particleCpuInstanceShader, state);
        }
        if (emitter.runtime.material.selfShadowStrength > 0.0f && h.particleSelfShadowRT.IsValid()) {
            RequestDrawPipeline(sink, h.particleSelfShadowShader, h.particlePSO, h.particleSelfShadowRT);
        }
        const auto& trail = emitter.settings.trail;
        if (trail.trailEnabled && trail.trailRibbon) {
            request(h.trailShader, h.trailPSO);
        }
    }
    if (distortion) {
        // 屈折元の退避 (CaptureParticleSceneColor)。退避先は Execute の中で初めて作られる。
        auto& copyShader = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().copyColorShader;
        if (!ctx.resources.Get(copyShader)) {
            copyShader = ctx.resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
        }
        RequestDrawPipelineWithLayout(sink, copyShader, h.postprocPSO, DefaultColorTargetLayout());
    }
}

void ParticlePass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Read(resname::DECAL_DEPTH).Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP)
           .Read(resname::LIGHT_COOKIE_ATLAS).ReadWrite(resname::HDR)
           .WriteBlackboard(bbkey::PARTICLE_VIEW_DRAWS);
}

void ParticlePass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteParticlePass(ctx);
}

void ParticleOverdrawPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.ReadWrite(resname::HDR).ReadBlackboardIfWritten(bbkey::PARTICLE_VIEW_DRAWS);
}

void ParticleOverdrawPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    const auto& h = ctx.handles;
    auto& resources = ctx.resources;
    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    if (!resources.Get(particles.particleOverdrawShader)) {
        particles.particleOverdrawShader = resources.Shaders().Load("Assets/Shaders/Debug/ParticleOverdraw.hlsl");
    }
    if (!resources.Get(particles.particleHeatmapShader)) {
        particles.particleHeatmapShader = resources.Shaders().Load("Assets/Shaders/Debug/OverdrawHeatmap.hlsl");
    }
    // 計数先は Execute の中で初めて作られるので、構成を値で渡す。
    const auto layout = DefaultColorTargetLayout();
    RequestDrawPipelineWithLayout(sink, particles.particleOverdrawShader, h.particlePSO, layout);
    RequestDrawPipelineWithLayout(sink, particles.particleCpuInstanceOverdrawShader, h.particlePSO, layout);
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    if (hdr.IsValid()) {
        RequestDrawPipeline(sink, particles.particleHeatmapShader,
            ctx.settings.particleOverdrawIncludeModels ? h.volumetricCloudPSO : h.postprocPSO, hdr);
    }
}

bool ParticleOverdrawPass::IsEnabled(const RenderPassContext& ctx) const
{
    return ctx.settings.particleOverdrawView;
}

void ParticleOverdrawPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteParticleOverdrawPass(ctx);
}

void ParticleReactivePass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Read(resname::DECAL_DEPTH).ReadWrite(resname::HDR).ReadBlackboardIfWritten(bbkey::PARTICLE_VIEW_DRAWS);
}

void ParticleReactivePass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.renderInputs || ctx.renderInputs->View().particles.empty()) {
        return;
    }
    const auto& h = ctx.handles;
    auto& resources = ctx.resources;
    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    if (!resources.Get(particles.particleReactiveShader)) {
        particles.particleReactiveShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactive.hlsl");
    }
    if (!resources.Get(particles.particleReactiveGpuShader)) {
        particles.particleReactiveGpuShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactiveGPU.hlsl");
    }
    // 反応マスクは本番描画と同じ形を数え直す。描画先は Execute の中で初めて作られるので、構成を値で渡す。
    const auto layout = DefaultColorTargetLayout();
    RequestDrawPipelineWithLayout(sink, particles.particleReactiveShader, h.particlePSO, layout);
    RequestDrawPipelineWithLayout(sink, particles.particleCpuInstanceReactiveShader, h.particlePSO, layout);
    RequestDrawPipelineWithLayout(sink, particles.particleReactiveGpuShader, h.particleGpuPSO, layout);
}

bool ParticleReactivePass::IsEnabled(const RenderPassContext& ctx) const
{
    return ctx.settings.IsTaaActive();
}

void ParticleReactivePass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteParticleReactivePass(ctx);
}
}
