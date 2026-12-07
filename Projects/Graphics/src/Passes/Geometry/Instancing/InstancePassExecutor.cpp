/// @file    InstancePassExecutor.cpp
/// @brief   配置物の 1 パスぶんの実行の実装。入力の選別、GPU カリングの Dispatch の貯め込みと記録、セットごとの描画の送信。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstancePassExecutor.hpp"
#include "InstanceGpuCuller.hpp"
#include "InstanceInputRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceSetSubmitter.hpp"
#include "InstanceVisibility.hpp"
#include "../../../Renderer/Visibility/GpuCullDrawQueue.hpp"
#include "InstanceLodRules.hpp"
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/Geometry/ViewOcclusion.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace fbzz::renderer::instancing {
InstancePassExecutor::InstancePassExecutor(RenderPassContext& ctx, const InstancePassPlan& plan)
    : m_ctx(ctx), m_plan(plan), m_pass(plan.pass), m_scene(ctx.renderInputs)
{
}

bool InstancePassExecutor::ResourcesCurrent() const
{
    return m_cache->generation==m_resourceGeneration && m_ctx.resources.Lifetime().FrameStamp()==m_resourceFrame;
}

bool InstancePassExecutor::SameOcclusionPublication() const
{
    return m_ctx.renderInputs.get()==m_scene.get() && m_ctx.occlusionPreparedCuller==m_preparedCuller
        && m_ctx.occlusionPreparedCullerVersion==m_preparedCullerVersion && m_ctx.occlusionPreparedResourceFrame==m_occlusionFrame
        && m_ctx.occlusionPreparedResourceEpoch==m_occlusionEpoch;
}

bool InstancePassExecutor::OcclusionCurrent() const
{
    return SameOcclusionPublication() && IsViewOcclusionCurrent(m_ctx);
}

bool InstancePassExecutor::UsesOcclusion(const ComputeCall& call)
{
    return call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid() || call.srvBuffers[srv::INSTANCE_OCCLUSION].IsValid();
}

void InstancePassExecutor::SubmitSet(const RenderInstanceInput& input,InstanceSource& source,const InstanceView& view,
    const ComputeCall* selection,const VegetationCandidates& vegetation) const
{
    const InstanceSetSubmitter submitter(m_ctx,*m_cache,m_plan,*m_frustum,m_countStatistics);
    if (selection) {
        const InstanceSetSelection selected{selection->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],selection->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)],0,vegetation};
        submitter.Submit(input,source,view,&selected,nullptr);
    } else {
        auto* occlusion=view.culling.w>0 && OcclusionCurrent() ? m_ctx.occlusionCuller : nullptr;
        submitter.Submit(input,source,view,nullptr,occlusion);
    }
}

bool InstancePassExecutor::SubmitPending()
{
    if (!ResourcesCurrent()) {
        return false;
    }
    if (m_dispatches.empty()) {
        return true;
    }
    const bool needsProof=std::any_of(m_dispatches.begin(),m_dispatches.end(),&InstancePassExecutor::UsesOcclusion);
    std::vector<uint8_t> recorded(m_dispatches.size());
    if (!needsProof || OcclusionCurrent()) {
        const bool hasHiZ=std::any_of(m_dispatches.begin(),m_dispatches.end(),[](const auto& call) {
            return call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid();
        });
        if (hasHiZ) {
            FBZZ_PROFILE_SCOPE("InstanceVisibility::GpuTerrainHiZ");
            gpu_cull_detail::TryDispatchSequence(m_ctx.renderer,m_ctx.resources,m_dispatches,recorded);
        } else {
            gpu_cull_detail::TryDispatchSequence(m_ctx.renderer,m_ctx.resources,m_dispatches,recorded);
        }
    }
    for (const auto& set : m_pending) {
        // A retired resource frame cannot receive either the indirect draw or its fallback.
        if (!ResourcesCurrent()) {
            return false;
        }
        const ComputeCall* selection=nullptr;
        if (set.selection!=NO_SELECTION && recorded[set.selection]) {
            const auto& call=m_dispatches[set.selection];
            // The dispatch wait and earlier draw setup can pump callbacks that retire the view proof.
            if (!UsesOcclusion(call) || OcclusionCurrent()) {
                selection=&call;
            }
            if (selection && call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid()) {
                FBZZ_PROFILE_SCOPE("InstanceVisibility::GpuTerrainHiZSubmitted");
            }
        }
        SubmitSet(*set.input,*set.source,set.view,selection,set.vegetation);
    }
    m_dispatches.clear();
    m_pending.clear();
    return ResourcesCurrent();
}

void InstancePassExecutor::Run()
{
    if (!m_scene || m_scene->View().instances.empty()) {
        return;
    }
    RenderPassContext& ctx = m_ctx;
    auto& cache=InstanceResources::Acquire(ctx.resources);
    m_cache=&cache;
    m_resourceGeneration=cache.generation;
    m_resourceFrame=ctx.resources.Lifetime().FrameStamp();
    cache.UpdateWindFrame(ctx);
    m_frame=MakeCameraFrameCB(ctx.camera,ctx.taaJitterNdcX,ctx.taaJitterNdcY);
    if (m_pass==InstancePass::CAPTURE) {
        m_frame.projection=ctx.camera.GetProjectionMatrix();
        m_frame.viewProjection=m_frame.projection*m_frame.view;
        m_frame.invViewProjection=math::Matrix4::Inverse(m_frame.viewProjection);
    }
    m_cameraFrustum=math::Frustum::FromViewProjection(ctx.camera.GetGpuViewProjection());
    m_frustum=m_plan.lightFrustum ? m_plan.lightFrustum : &m_cameraFrustum;
    m_countStatistics=m_pass==InstancePass::GBUFFER || (m_pass==InstancePass::FORWARD && !ctx.isDeferred);
    m_preparedCuller=ctx.occlusionPreparedCuller;
    m_preparedCullerVersion=ctx.occlusionPreparedCullerVersion;
    m_occlusionFrame=ctx.occlusionPreparedResourceFrame;
    m_occlusionEpoch=ctx.occlusionPreparedResourceEpoch;
    if (m_pass!=InstancePass::SHADOW) {
        ctx.resources.Update(ctx.handles.frameCB,&m_frame,sizeof(m_frame));
    }
    for (const auto& input : m_scene->View().instances) {
        if (!ProcessInput(input)) {
            return;
        }
    }
    SubmitPending();
}

bool InstancePassExecutor::ProcessInput(const RenderInstanceInput& input)
{
    RenderPassContext& ctx = m_ctx;
    InstanceResources& cache = *m_cache;
    const InstancePassPlan& plan = m_plan;
    const InstancePass pass = m_pass;
    const auto& scene = m_scene;
    const auto& frame = m_frame;
    const math::Frustum& frustum = *m_frustum;
    const bool countStatistics = m_countStatistics;
    const bool forwardPass = plan.UsesForwardShader();
    InstanceGpuCuller gpuCuller(ctx,cache);
    if (input.selectionOnly && pass != InstancePass::SELECTION) {
        return true;
    }
    if (!HasValidInput(ctx, input)) {
        return true;
    }
    if (!plan.acceptInput(input, ctx.isDeferred, plan.excludedOwner)) {
        return true;
    }
    if (!plan.excludedIndices.empty() && std::binary_search(plan.excludedIndices.begin(), plan.excludedIndices.end(),
        static_cast<uint32_t>(input.identity[1]))) {
        return true;
    }
    if (!ResourcesCurrent()) {
        return false;
    }
    auto* preparedSource=cache.PrepareSource(ctx,input,[this](const InstanceSource&) { return SubmitPending(); });
    if (!preparedSource || !ResourcesCurrent()) {
        return false;
    }
    auto& source=*preparedSource;
    if (countStatistics) {
        ctx.statsTotalObjects+=static_cast<int>(source.activeCount);
    }
    if (source.activeCount==0) {
        return true;
    }
    if (pass==InstancePass::VELOCITY && !source.moved && std::none_of(input.parts.begin(),input.parts.end(),
        [](const auto& part) { return LeafAnimated(part.mesh.material); })) {
        return true;
    }
    auto view=MakeInstanceView(ctx,input,frustum,pass==InstancePass::SHADOW);
    if (plan.shadowView) {
        ConfigureShadowLod(view, *plan.shadowView, input.vegetationBudget.enabled);
    }
    if (pass==InstancePass::SELECTION) {
        view.culling.w=0;
    }
    if (SourceShadowMinimumLod(source,view.forward.w)==SHADOW_CASTER_CULLED) {
        return true;
    }
    const auto sourceVisibility=SourceVisibility(source,view,frustum);
    if (sourceVisibility!=VisibilityResult::VISIBLE) {
        if (countStatistics) {
            CountRejected(ctx,sourceVisibility,static_cast<int>(source.activeCount));
        }
        return true;
    }
    if (view.culling.w>0 && source.hasBounds && source.finiteBounds && SameOcclusionPublication()
        && IsViewAabbOccluded(ctx,math::Matrix4::Identity(),source.boundsMin,source.boundsMax)) {
        if (countStatistics) {
            ctx.statsOcclusionCulled+=static_cast<int>(source.activeCount);
        }
        return true;
    }
    // 詳細度の上限を指定していない草木も、初めて遮蔽を調べるときに区画境界を作る。
    if (view.culling.w > 0 && !source.vegetationPrepared && source.activeCount >= MIN_GPU_PLACEMENTS) {
        const bool hasFoliage = std::any_of(input.parts.begin(), input.parts.end(),
            [](const auto& part) { return UsesAlphaShadow(part.mesh.material); });
        if (hasFoliage) {
            source.PrepareVegetationCells();
        }
    }

    bool residentShaders=true;
    for (const auto& part : input.parts) {
        const auto& material = part.mesh.material;
        if (forwardPass) {
            if (pass == InstancePass::FORWARD && (material.capabilities.blend != BlendMode::OPAQUE_BLEND
                || (ctx.isDeferred && material.shaderCapabilities.SupportsGBuffer()))) {
                return true;
            }
            residentShaders = residentShaders && ctx.resources.Get(cache.ForwardShader(ctx.resources, material));
            return true;
        }
        const InstanceShaderSlot shaderSlot = ResidentShaderSlot(pass, material);
        residentShaders = residentShaders && ctx.resources.Get(cache.shaders[shaderSlot]);
    }
    VegetationCandidates vegetation;
    auto selection=plan.enableGpu && residentShaders
        ? gpuCuller.Prepare(input,source,view,frustum,plan.hierarchy,scene.get(),frame.viewProjection,vegetation) : std::nullopt;
    if (selection) {
        m_pending.push_back({&input,&source,view,m_dispatches.size(),vegetation});
        m_dispatches.push_back(std::move(*selection));
    } else if (!m_dispatches.empty()) {
        m_pending.push_back({&input,&source,view,NO_SELECTION});
    }
    else {
        SubmitSet(input,source,view,nullptr,{});
    }
    return true;
}
} // namespace fbzz::renderer::instancing
