/// @file    InstanceSetSubmitter.cpp
/// @brief   配置物 1 セットの描画の送信の実装。部品ごとの DrawCall を組み立て、通常・間接・メッシュシェーダーの経路で送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceSetSubmitter.hpp"
#include "../GeometryPipelineRequests.hpp"
#include "../RenderScenePassHelpers.hpp"
#include "InstanceLodRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceVisibility.hpp"
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/Visibility/GpuGeometrySelection.hpp>
#include <Graphics/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Passes/Geometry/MaterialPipelines.hpp>
#include <Graphics/Passes/Geometry/ForwardShadingBindings.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace fbzz::renderer::instancing {
void InstanceSetSubmitter::Submit(const RenderInstanceInput& input,InstanceSource& source,const InstanceView& view,
    const InstanceSetSelection* selection,OcclusionCuller* occlusion) const
{
    RenderPassContext& ctx = m_ctx;
    const InstancePassPlan& plan = m_plan;
    const bool countStatistics = m_countStatistics;
    const auto pass = plan.pass;
    float cardWireframe = 0.0f;
    if (pass == InstancePass::FORWARD && ctx.settings.IsWireframe()) {
        cardWireframe = ctx.settings.IsUnlit() ? 2.0f : 1.0f;
    }
    const bool gpu=selection!=nullptr;
    const auto sourceMinimumLod=SourceShadowMinimumLod(source,view.forward.w);
    if (sourceMinimumLod==SHADOW_CASTER_CULLED) {
        return;
    }
    const auto firstPossibleLod=std::min(sourceMinimumLod,input.lodCount-1u);
    // GPU visibility stays on the GPU; unresolved candidates must not be reported as visible CPU objects.
    /// @see Docs/design/instanced-mesh.md カリング統計の完全性。
    if (gpu && countStatistics) {
        const auto& candidates=selection->vegetation;
        ctx.statsGpuVisibilityUnknownObjects+=static_cast<int>(candidates.partitioned ? candidates.active : source.activeCount);
        ctx.statsFrustumCulled+=static_cast<int>(candidates.frustum);
        ctx.statsDistanceCulled+=static_cast<int>(candidates.distance);
        ctx.statsOcclusionCulled += static_cast<int>(candidates.occluded);
    }
    InstanceCpuSelector::VisibleSlots visible;
    std::array<ResourceHandle<StructuredBufferTag>,4> cpuIds{};
    if (!gpu) {
        visible = InstanceCpuSelector(ctx,input,source,view,m_frustum,occlusion,countStatistics).Select();
    }
    if (!gpu && ctx.settings.gpuInstancing && ctx.resources.Get(source.gpu)) {
        for (uint32_t lod=0;lod<input.lodCount;++lod) {
            if (!visible[lod].empty()) {
                cpuIds[lod]=m_cache.cpuIds.Acquire(ctx.resources,visible[lod].size(),sizeof(uint32_t));
                ctx.resources.Update(cpuIds[lod],visible[lod].data(),visible[lod].size()*sizeof(uint32_t));
            }
        }
    }
    const SetDraw set{input,source,view,selection,visible,cpuIds,firstPossibleLod,cardWireframe};
    for (uint32_t partIndex=0;partIndex<input.parts.size();++partIndex) {
        DrawPart(set,partIndex);
    }
}

void InstanceSetSubmitter::DrawPart(const SetDraw& set,uint32_t partIndex) const
{
    RenderPassContext& ctx = m_ctx;
    InstanceResources& cache = m_cache;
    const InstancePassPlan& plan = m_plan;
    const auto& input = set.input;
    auto& source = set.source;
    const auto& view = set.view;
    const auto* selection = set.selection;
    const auto& visible = set.visible;
    const auto& cpuIds = set.cpuIds;
    const auto firstPossibleLod = set.firstPossibleLod;
    const float cardWireframe = set.cardWireframe;
    const auto pass = plan.pass;
    const auto* shadowView = plan.shadowView;
    const bool forwardPass = plan.UsesForwardShader();
    const bool gpu = selection != nullptr;
    const auto& part=input.parts[partIndex];
    const auto& material=part.mesh.material;
    if ((pass == InstancePass::FORWARD || pass == InstancePass::GBUFFER)
        && material.capabilities.blend != BlendMode::OPAQUE_BLEND) {
        return;
    }
    const bool standard=material.shaderCapabilities.SupportsGBuffer();
    if (pass==InstancePass::GBUFFER && !standard) {
        return;
    }
    if (forwardPass && ctx.isDeferred && standard) {
        return;
    }
    if (gpu && part.lod<firstPossibleLod) {
        return;
    }
    if (!gpu && visible[part.lod].empty()) {
        return;
    }
    DrawCall draw;
    draw.vertexBuffer=part.mesh.Geometry().vertexBuffer;
    draw.indexBuffer=part.mesh.Geometry().indexBuffer;
    draw.indexCount=part.mesh.Geometry().indexCount;
    draw.vertexCount=part.mesh.Geometry().vertexCount;
    draw.pipelineState=pass==InstancePass::SHADOW || pass==InstancePass::CAPTURE
        ? GetOrCreateMaterialPSO(ctx.resources,BlendMode::OPAQUE_BLEND,material.doubleSided,material.depthBias,material.depthBiasSlope,false)
        : MaterialPipeline(ctx,material);
    draw.constantBuffers[cb::CAMERA] = plan.CameraBuffer(ctx);
    draw.constantBuffers[cb::OBJECT]=ctx.handles.objectCB;
    draw.constantBuffers[cb::ADVANCED_GRAPHICS]=ctx.handles.advancedGraphicsCB;
    draw.constantBuffers[cb::POSTPROC]=cache.windFrame;
    PerObjectCB identity{};
    identity.objectParams.y = cardWireframe;
    ctx.resources.Update(ctx.handles.objectCB,&identity,sizeof(identity));
    for (size_t i=0;i<material.textures.size();++i) {
        draw.textures[i]=material.textures[i];
    }
    ctx.resources.Update(cache.material,material.gbufferParams.data(),material.gbufferParams.size());
    draw.constantBuffers[cb::MATERIAL]=cache.material;
    draw.shader = cache.shaders[ResidentShaderSlot(pass, material)];
    if (forwardPass) {
        draw.shader = cache.ForwardShader(ctx.resources, material);
        if (!standard && !ctx.resources.Get(draw.shader)
            && cache.warnedCustom.insert({material.shader.id,material.shader.gen}).second) {
            const auto* sourceShader = ctx.resources.Get(material.shader);
            FBZZ_LOG_WARN("Instance rendering: individual forward draws for %s",
                sourceShader ? sourceShader->GetPath().c_str() : "unavailable shader");
        }
        draw.constantBuffers[cb::MATERIAL]=material.paramsBuffer;
        draw.constantBuffers[cb::LIGHT]=ctx.handles.lightCB;
        draw.constantBuffers[cb::SHADOW]=ctx.handles.shadowCB;
        if (pass != InstancePass::CAPTURE) {
            BindForwardShadingResources(draw, ctx);
            draw.textures[srv::SHADOW] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
        }
        draw.textures[srv::IBL_IRRADIANCE]=ctx.handles.iblIrradiance;
        draw.textures[srv::IBL_PREFILTER]=ctx.handles.iblPrefilter;
        draw.textures[srv::IBL_BRDF_LUT]=ctx.handles.iblBrdfLut;
        if (pass==InstancePass::CAPTURE) {
            draw.constantBuffers[cb::SHADOW]=ctx.handles.reflectionProbeCaptureShadowCB;
            BindForwardShadingResources(draw,ctx,true);
            draw.constantBuffers[cb::PUNCTUAL_SHADOW]=ctx.handles.reflectionProbeCapturePunctualCB;
            for (uint32_t slot : {8u,16u,17u,18u,23u,24u,28u,31u}) {
                draw.textures[slot]={};
            }
            // 鏡などの面撮影は、通常のメッシュと同じく主ビューの IBL と画面空間の項を切った b8 で照らす。
            if (ctx.surfaceCaptureAdvancedCB.IsValid()) {
                draw.constantBuffers[cb::ADVANCED_GRAPHICS]=ctx.surfaceCaptureAdvancedCB;
                draw.textures[srv::IBL_IRRADIANCE]=ctx.handles.iblIrradiance;
                draw.textures[srv::IBL_PREFILTER]=ctx.handles.iblPrefilter;
                draw.textures[srv::IBL_BRDF_LUT]=ctx.handles.iblBrdfLut;
            }
        }
    }
    if (pass==InstancePass::VELOCITY) {
        draw.textures[srv::DEPTH]=ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    }
    const bool instanced=ctx.resources.Get(source.gpu) && ctx.resources.Get(draw.shader)
        && (gpu || ctx.resources.Get(cpuIds[part.lod]));
    if (instanced) {
        draw.instanceBuffer=source.gpu;
        draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)]=gpu ? selection->ids : cpuIds[part.lod];
        draw.instanceCount=gpu ? view.counts[0] : static_cast<uint32_t>(visible[part.lod].size());
        if (gpu) {
            draw.indirectArguments=selection->arguments;
            draw.indirectArgumentOffset=(selection->firstArgument+partIndex)*sizeof(GpuGeometryIndexedArguments);
            draw.indirectInstanceOffset=true;
        }
    }
    const bool clustered = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER
        && !ctx.settings.IsWireframe() && ctx.renderer.SupportsMeshShaders() && LeafAnimated(material)
        && part.mesh.Geometry().clusterLod && (pass == InstancePass::GBUFFER || (pass == InstancePass::SHADOW && shadowView));
    if (clustered && (instanced || source.activeCount <= 32u)) {
        const auto jittered = pass == InstancePass::SHADOW ? shadowView->viewProjection
            : MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY).viewProjection;
        const auto clusterVp = pass == InstancePass::SHADOW ? jittered : ctx.camera.GetGpuViewProjection();
        const MeshletClusterView clusterView{clusterVp,
            pass == InstancePass::SHADOW ? shadowView->viewportSize : ctx.width,
            pass == InstancePass::SHADOW ? shadowView->viewportSize : ctx.height};
        const auto meshPass = pass == InstancePass::GBUFFER ? MeshletDrawPass::GBUFFER
            : UsesAlphaShadow(material) ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
        if (instanced) {
            const auto argumentIndex = gpu ? selection->firstArgument + partIndex : UINT32_MAX;
            const MeshletClusterInstances instances{source.gpu, draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)], draw.indirectArguments,
                argumentIndex, draw.instanceCount};
            if (TrySubmitInstancedClusterDraw(ctx, jittered, clusterView, part.mesh, meshPass, draw, instances)) {
                return;
            }
        } else {
            auto prototype = draw;
            if (pass == InstancePass::GBUFFER) {
                prototype.shader = ctx.handles.gbufferShader;
            } else {
                prototype.shader = UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : ctx.handles.shadowShader;
            }
            for (uint32_t slot : visible[part.lod]) {
                PerObjectCB object{};
                object.world = source.rows[slot].world;
                object.worldInvTranspose = source.rows[slot].normal;
                ctx.resources.Update(ctx.handles.objectCB, &object, sizeof(object));
                auto meshDraw = prototype;
                if (TryPrepareMeshletDraw(ctx.resources, ctx.renderer, jittered, object.world,
                        meshPass, part.mesh, false, meshDraw, ctx.frustumCullingEnabled, false, &clusterView)) {
                    SubmitMeshletDraw(ctx, meshDraw, meshPass);
                } else if (pass == InstancePass::SHADOW) {
                    SubmitCountedShadow(ctx, prototype);
                }
                else {
                    SubmitCounted(ctx, prototype);
                }
            }
            return;
        }
    }
    if (instanced) {
        if (pass==InstancePass::SHADOW) {
            SubmitCountedShadow(ctx,draw);
        }
        else if (forwardPass && !standard) {
            FBZZ_PROFILE_SCOPE("InstanceDraw::CustomResidentForward");
            SubmitCounted(ctx,draw);
        } else {
            SubmitCounted(ctx,draw);
        }
    } else {
        // インスタンシングが使えないときは、同じパスの個別描画用シェーダーを選ぶ。
        switch (pass) {
        case InstancePass::GBUFFER:
            draw.shader = ctx.handles.gbufferShader;
            break;
        case InstancePass::FORWARD:
        case InstancePass::CAPTURE:
            draw.shader = material.shader;
            break;
        case InstancePass::VELOCITY:
            draw.shader = cache.shaders[DRAW_VELOCITY_SHADER];
            break;
        case InstancePass::SHADOW:
            draw.shader = UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : ctx.handles.shadowShader;
            break;
        default:
            draw.shader = cache.shaders[DRAW_ALPHA_SELECTION_SHADER];
            break;
        }
        for (uint32_t slot : visible[part.lod]) {
            PerObjectCB object{}; object.world=source.rows[slot].world;
            object.worldInvTranspose=pass==InstancePass::VELOCITY ? source.rows[slot].previousWorld : source.rows[slot].normal;
            object.objectParams.y = cardWireframe;
            ctx.resources.Update(ctx.handles.objectCB,&object,sizeof(object));
            if (pass==InstancePass::SHADOW) {
                SubmitCountedShadow(ctx,draw);
            } else {
                SubmitCounted(ctx,draw);
            }
        }
    }
}
} // namespace fbzz::renderer::instancing
