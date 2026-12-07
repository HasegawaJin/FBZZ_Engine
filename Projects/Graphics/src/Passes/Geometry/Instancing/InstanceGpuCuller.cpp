/// @file    InstanceGpuCuller.cpp
/// @brief   配置物の GPU カリングの実装。可視 ID・間接描画引数・ビュー入力のバッファと Dispatch を用意する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceGpuCuller.hpp"
#include "InstanceInputRules.hpp"
#include "InstanceVisibility.hpp"
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/Visibility/GpuGeometrySelection.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Passes/Geometry/ViewOcclusion.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <algorithm>
#include <array>
#include <cstdint>

namespace fbzz::renderer::instancing {
VegetationCandidates InstanceGpuCuller::PrepareVegetationDispatch(const InstanceSource& source,const InstanceView& view,
    std::span<const math::Frustum> frusta,std::vector<uint32_t>& parameters,const OcclusionCuller* occlusion)
{
    FBZZ_PROFILE_SCOPE("InstanceVisibility::VegetationCells");
    VegetationCandidates result;
    result.partitioned=true;
    const size_t maxGroups=source.vegetationCells.size()+(source.activeCount+INSTANCE_GROUP_SIZE-1)/INSTANCE_GROUP_SIZE;
    parameters.reserve(parameters.size()+3*maxGroups);
    for (const auto& cell : source.vegetationCells) {
        const auto visibility=CellVisibility(cell,view,frusta);
        if (visibility==VisibilityResult::FRUSTUM_CULLED) {
            result.frustum+=cell.count;
        }
        else if (visibility==VisibilityResult::DISTANCE_CULLED) {
            result.distance+=cell.count;
        }
        else if (IsVegetationCellOccluded(cell, view.culling.x, occlusion)) {
            result.occluded += cell.count;
        }
        else {
            result.active+=cell.count;
            for (uint32_t rank=0;rank<cell.count;rank+=INSTANCE_GROUP_SIZE) {
                parameters.push_back(cell.first+rank);
                parameters.push_back(std::min(INSTANCE_GROUP_SIZE,cell.count-rank));
                parameters.push_back(rank);
            }
        }
    }
    return result;
}

void InstanceGpuCuller::BindShadowHiZ(InstanceView& view,const InstanceShadowView& light,ComputeCall& compute)
{
    if (!light.hierarchy.depths.IsValid()) {
        return;
    }
    view.terrainViewProjection=light.viewProjection;
    view.terrainDepth[0]=light.hierarchy.width;
    view.terrainDepth[1]=light.hierarchy.height;
    view.shadowViewport={light.viewportX,light.viewportY,light.viewportSize,light.hierarchy.reversedZ ? 1u : 0u};
    compute.srvBuffers[TERRAIN_HIZ_SLOT]=light.hierarchy.depths;
}
bool InstanceGpuCuller::CanPrepare(const RenderInstanceInput& input,const InstanceSource& source,uint32_t slotCount) const
{
    if (!m_ctx.settings.bulkInstanceGpuCulling || !m_ctx.settings.gpuInstancing || !m_ctx.renderer.SupportsIndirectDraw()
        || !m_ctx.resources.Get(source.gpu) || slotCount<MIN_GPU_PLACEMENTS || !m_ctx.resources.Get(m_cache.shaders[INSTANCE_CULL_SHADER])) {
        return false;
    }
    // Native Profiler measurements favor CPU-visible-ID instancing for small sets; explicit Indirect/Mesh mode keeps the GPU comparison available.
    if ((m_ctx.settings.geometryDrawMode==GeometryDrawMode::CPU
        || m_ctx.settings.geometryDrawMode==GeometryDrawMode::GPU_INSTANCE_INDIRECT) && slotCount<32768) {
        return false;
    }
    return std::all_of(input.parts.begin(),input.parts.end(),[](const auto& part) {
        return part.mesh.material.shaderCapabilities.SupportsGBuffer();
    });
}
std::optional<ComputeCall> InstanceGpuCuller::PrepareBuffers(const RenderInstanceInput& input,InstanceSource& source,
    InstanceView& view,std::span<const math::Frustum> frusta,ResourceHandle<ShaderTag> shader,
    VegetationCandidates* candidateCounts,const OcclusionCuller* occlusion)
{
    const uint32_t viewCount=static_cast<uint32_t>(frusta.size());
    std::vector<uint32_t> parameters;
    parameters.reserve(input.parts.size());
    for (const auto& part : input.parts) {
        parameters.push_back(part.lod);
    }
    const bool useCells = input.vegetationBudget.enabled || (occlusion && source.vegetationCells.size() > 1);
    if (useCells && !source.vegetationCells.empty()) {
        const auto candidates=PrepareVegetationDispatch(source,view,frusta,parameters,occlusion);
        if (candidates.active==0) {
            return {};
        }
        if (!m_ctx.resources.Get(source.vegetationGpu)) {
            source.vegetationGpu=m_ctx.resources.Buffers().CreateGpuLocalStructured(source.vegetationSlots.data(),
                static_cast<uint32_t>(source.vegetationSlots.size()),sizeof(uint32_t));
        }
        if (!m_ctx.resources.Get(source.vegetationGpu)) {
            return {};
        }
        if (candidateCounts) {
            *candidateCounts=candidates;
        }
        view.vegetation[3]=static_cast<uint32_t>((parameters.size()-input.parts.size())/3);
        view.counts[0]=candidates.active;
    }
    const uint32_t idsPerView=view.counts[0]*view.counts[1];
    std::vector<GpuGeometryIndexedArguments> initial;
    initial.reserve(input.parts.size()*viewCount);
    for (uint32_t viewIndex=0;viewIndex<viewCount;++viewIndex) {
        const uint32_t firstId=viewIndex*idsPerView;
        for (const auto& part : input.parts) {
            initial.push_back({firstId+part.lod*view.counts[0],part.mesh.Geometry().indexCount,0,0,0,0});
        }
    }
    const auto ids=m_cache.ids.Acquire(m_ctx.resources,static_cast<size_t>(idsPerView)*viewCount,sizeof(uint32_t));
    const auto args=m_cache.arguments.Acquire(m_ctx.resources,initial.size(),sizeof(GpuGeometryIndexedArguments));
    const auto viewBuffer=m_cache.views.Acquire(m_ctx.resources,viewCount,sizeof(InstanceView));
    const auto partsBuffer=m_cache.partLods.Acquire(m_ctx.resources,parameters.size(),sizeof(uint32_t));
    if (!m_ctx.resources.Get(ids)||!m_ctx.resources.Get(args)||!m_ctx.resources.Get(viewBuffer)||!m_ctx.resources.Get(partsBuffer)) {
        return {};
    }
    m_ctx.resources.Update(partsBuffer,parameters.data(),parameters.size()*sizeof(uint32_t));
    m_ctx.resources.Update(args,initial.data(),initial.size()*sizeof(GpuGeometryIndexedArguments));
    ComputeCall compute;
    compute.shader=shader;
    compute.srvBuffers[srv::CULL_CANDIDATES]=source.gpu;
    compute.srvBuffers[srv::CULL_VIEW]=viewBuffer;
    compute.srvBuffers[srv::INSTANCE_PART_LODS]=partsBuffer;
    compute.uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)] = ids;
    compute.uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)] = args;
    compute.dispatchX=(view.counts[0]+63)/64;
    if (view.vegetation[3]!=0) {
        compute.srvBuffers[VEGETATION_SLOTS]=source.vegetationGpu;
        compute.dispatchX=std::min(view.vegetation[3],MAX_DISPATCH_X);
        compute.dispatchY=(view.vegetation[3]+MAX_DISPATCH_X-1)/MAX_DISPATCH_X;
    }
    return compute;
}
std::optional<ComputeCall> InstanceGpuCuller::Prepare(const RenderInstanceInput& input,InstanceSource& source,
    InstanceView view,const math::Frustum& frustum,const GpuHiZ* hierarchy,const RenderInputs* scene,
    const math::Matrix4& viewProjection,VegetationCandidates& candidateCounts)
{
    if (!CanPrepare(input,source,view.counts[0])) {
        return {};
    }
    const auto* occlusion = view.culling.w > 0 && IsViewOcclusionCurrent(m_ctx) ? m_ctx.occlusionCuller : nullptr;
    auto compute=PrepareBuffers(input,source,view,std::span{&frustum,1},m_cache.shaders[INSTANCE_CULL_SHADER],&candidateCounts,occlusion);
    if (!compute) {
        return {};
    }
    const auto currentHiZ=[&] {
        return hierarchy && hierarchy->reversedZ && hierarchy->width==m_ctx.width && hierarchy->height==m_ctx.height
            && hierarchy->width!=0 && hierarchy->height!=0 && SupportsTerrainHiZMode(m_ctx)
            && m_ctx.resources.Get(hierarchy->depths) && m_ctx.renderInputs.get()==scene && IsViewOcclusionCurrent(m_ctx);
    };
    const bool useHiZ=hierarchy && HasHiZMaterials(input) && currentHiZ();
    if (useHiZ) {
        view.terrainViewProjection=viewProjection;
        view.terrainDepth={hierarchy->width,hierarchy->height,0,0};
        view.culling.w=0.0f;
        compute->srvBuffers[TERRAIN_HIZ_SLOT]=hierarchy->depths;
    } else if (view.culling.w > 0) {
        if (!IsViewOcclusionCurrent(m_ctx)) {
            return {};
        }
        if (!m_ctx.resources.Get(m_ctx.occlusionGpuRows)) {
            std::array<math::Vector4, OcclusionCuller::kGpuRows> rows;
            m_ctx.occlusionCuller->CopyGpuRows(rows);
            m_ctx.occlusionGpuRows=m_cache.occlusion.Acquire(m_ctx.resources,rows.size(),sizeof(math::Vector4));
            if (!m_ctx.resources.Get(m_ctx.occlusionGpuRows)) {
                return {};
            }
            m_ctx.resources.Update(m_ctx.occlusionGpuRows,rows.data(),sizeof(rows));
        }
        compute->srvBuffers[srv::INSTANCE_OCCLUSION]=m_ctx.occlusionGpuRows;
    }
    m_ctx.resources.Update(compute->srvBuffers[srv::CULL_VIEW],&view,sizeof(view));
    // Buffer allocation/update may pump a callback that retires the prepared snapshot or view.
    if (useHiZ ? !currentHiZ() : view.culling.w>0 && !IsViewOcclusionCurrent(m_ctx)) {
        return {};
    }
    return compute;
}
} // namespace fbzz::renderer::instancing
