/// @file    RenderPipelineOcclusion.cpp
/// @brief   RenderPipeline が実行計画から遮蔽カリングの準備を導く部分 (GPU 遮蔽の可否と、深度の出どころの決定)。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include "Graphics/Features/Pipeline/RenderPipeline.hpp"
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>

#include <algorithm>

namespace fbzz::renderer {

void RenderPipeline::ResolveGpuOcclusion(RenderViewInputs& ctx) const
{
    // GPU によるオクルージョンカリング (GPU 側で「他の物に隠れて見えない物」を除く処理) をこのビューで使えるかを決める。
    // 深度のターゲットと、必要な 3 つのパス + 不透明描画のパスが全部揃っているときだけ有効にする。
    // パスが «揃っている» とは、登録されていて、かつ上書きで無効にされていないこと。
    const auto registeredAndEnabled = [this](std::string_view name) {
        const RenderPassOverride* over = m_setupCollector.FindOverride(name);
        if (over != nullptr && !over->enabled) {
            return false;
        }
        return std::any_of(m_passes.begin(), m_passes.end(),
            [name](const auto& pass) { return pass && pass->Name() == name; });
    };
    const std::string_view opaquePassName = ctx.isDeferred ? passname::DEFERRED_GBUFFER : passname::FORWARD_OPAQUE;
    ctx.gpuOcclusionEnabled = ctx.resourceRegistry.Target(OCCLUDER_DEPTH).IsValid()
        && SupportsViewGpuOcclusion(ViewVisibility{ctx})
        && registeredAndEnabled(DEPTH_PREPASS)
        && registeredAndEnabled(BUILD_OCCLUSION_HIZ)
        && registeredAndEnabled(CULL_OCCLUDED_MESHES)
        && registeredAndEnabled(opaquePassName);
}

void RenderPipeline::PrepareOcclusionForPlan(RenderViewInputs& ctx, const std::vector<size_t>& enabled)
{
    // オクルージョンカリング (隠れた物を描かない処理) の準備。今フレームの実行順を見て、どのパスが深度を作るかを調べる。
    // 除外されたパスの深度は使わないので、計画の実行順だけを見る。
    ctx.gpuOcclusionTerrain = false;
    OcclusionPasses occlusionPasses{false, false, false, false};
    if (ctx.occlusionCullingEnabled && ctx.occlusionCuller) {
        bool deferredDepth = false;
        bool depthPrepass = false;
        const auto& declaredPasses = m_graph.Declaration().Passes();
        for (const size_t passIndex : m_graph.GetLastReport().executionOrder) {
            // グラフのパス番号は enabled の添字と同じ順 (BuildGraph が enabled の順に追加する)。
            const IRenderPass& pass = *m_passes[enabled[passIndex]];
            switch (pass.GetOcclusionDepthRole()) {
            case OcclusionDepthRole::MESH_GBUFFER:
                occlusionPasses.meshGBuffer = true;
                break;
            case OcclusionDepthRole::MESH_FORWARD:
                occlusionPasses.meshForward = true;
                break;
            case OcclusionDepthRole::TERRAIN_GBUFFER:
                occlusionPasses.terrainGBuffer = true;
                break;
            case OcclusionDepthRole::TERRAIN_FORWARD:
                occlusionPasses.terrainForward = true;
                break;
            case OcclusionDepthRole::DEFERRED_DEPTH_COPY:
                deferredDepth = true;
                break;
            case OcclusionDepthRole::NONE:
                break;
            }
            if (declaredPasses[passIndex].name == DEPTH_PREPASS) {
                depthPrepass = true;
            }
        }

        // GBuffer の深度は、深度のコピーが同じ計画にあるときだけ遮蔽に使える。
        occlusionPasses.meshGBuffer = occlusionPasses.meshGBuffer && deferredDepth;
        occlusionPasses.terrainGBuffer = occlusionPasses.terrainGBuffer && deferredDepth;
        // GPU の深度はメッシュ選別に使う。地形・水面は同じビューの CPU 地形深度を参照する。
        ctx.gpuOcclusionTerrain = depthPrepass
            && (ctx.isDeferred ? occlusionPasses.terrainGBuffer : occlusionPasses.terrainForward);
    }
    PrepareViewOcclusion(ViewVisibility{ctx}, ctx, occlusionPasses);
}

} // namespace fbzz::renderer
