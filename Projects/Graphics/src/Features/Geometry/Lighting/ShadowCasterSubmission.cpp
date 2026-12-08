/// @file    ShadowCasterSubmission.cpp
/// @brief   収集済みの影 caster を、メッシュ・切り抜き・スキン・メッシュレットの別で DrawCall へ組み立てて提出する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 切り抜き・風のある材質の影が使う GPU 資源 (MaskedShadowResources) もここで作る。
#include "ShadowCaster.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer::shadow_detail {

void MaskedShadowResources::CreateResources(ResourceManager& resources)
{
    constexpr std::array<const char*,3> paths{"Assets/Shaders/Pipeline/Shadow/AlphaShadow.hlsl",
        "Assets/Shaders/Pipeline/Shadow/AlphaShadowInstanced.hlsl","Assets/Shaders/Pipeline/Shadow/AlphaShadowSkinned.hlsl"};
    for (size_t i=0; i<3; ++i) {
        shaders[i]=resources.Shaders().Load(paths[i]);
    }
    material=resources.Buffers().CreateConstant(96);
}

void MaskedShadowResources::ReleaseResources(ResourceManager& resources)
{
    resources.Release(material);
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    shaders={};
    material={};
    lastMaterial={};
    hasMaterial=false;
}

MaskedShadowResources& MaskedShadows(ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<MaskedShadowResources>();
}

/// @note b1 は 1 本を使い回すため更新と Submit は交互に行う。同一オブジェクトの連続 submesh は
/// @note world が同じなので InstanceBatcher が載せ直しを省く。
/// @note 方向光の動的な不透明メッシュ以外は、収集時の深度順を使う。
void EmitShadowCasters(RenderPassContext& ctx,
                       const std::vector<ShadowCaster>& casters,
                       int viewIndex, bool punctual,
                       const math::Matrix4& viewProjection, uint32_t viewportSize,
                       ShadowCasterFilter filter,
                       std::span<const DirectionalShadowBatchEntry> directionalBatchOrder)
{
    auto& h = ctx.handles;

    const uint32_t viewBit = 1u << viewIndex;
    const MeshletClusterView clusterView{viewProjection, viewportSize, viewportSize};

    // 変種を渡すのは静的メッシュ用のシェーダーで描く caster だけ。VS スキニングへ落ちた
    // caster は shader が違うので prototype が一致せず、束ねられずに 1 件ずつ出る。
    const auto gpuFrustum = math::Frustum::FromViewProjection(viewProjection);
    auto& masked=MaskedShadows(ctx.resources);
    InstanceBatcher maskedBatch(ctx,masked.shaders[0],ctx.settings.gpuInstancing ? masked.shaders[1] : ResourceHandle<ShaderTag>{},true,&gpuFrustum);
    InstanceBatcher batcher(ctx, h.shadowShader,
                            ctx.settings.gpuInstancing
                                ? h.shadowInstancedShader
                                : renderer::ResourceHandle<renderer::ShaderTag>{},
                            true, &gpuFrustum);

    auto nextBatch = directionalBatchOrder.begin();
    for (const auto& casterSlot : casters) {
        const uint32_t mask = punctual ? casterSlot.punctualMask : casterSlot.cascadeMask;
        if ((mask & viewBit) == 0) {
            continue;
        }
        const bool cacheable = punctual ? casterSlot.punctualCache : casterSlot.staticCache;
        if (filter != ShadowCasterFilter::ALL && (filter == ShadowCasterFilter::STATIC_ONLY) != cacheable) {
            continue;
        }

        // アルファや風などを持つ形状の位置は維持し、差し替え可能な位置だけをこのタイルの順序で埋める。
        const auto* orderedCaster = &casterSlot;
        if (!directionalBatchOrder.empty() && casterSlot.directionalBatchable) {
            const auto next = std::find_if(nextBatch, directionalBatchOrder.end(), [&](const auto& entry) {
                return (casters[entry.casterIndex].cascadeMask & viewBit) != 0;
            });
            assert(next != directionalBatchOrder.end());
            orderedCaster = &casters[next->casterIndex];
            nextBatch = next + 1;
        }
        const auto& caster = *orderedCaster;

        PerObjectCB objData{};
        objData.world          = caster.world;
        objData.objectParams.x = caster.lodDither;
        objData.objectParams.z = caster.gpuBones.current.IsValid() ? 1.0f : 0.0f;
        objData.objectParams.w = static_cast<float>(caster.gpuBones.currentOffset);

        renderer::DrawCall dc;
        dc.vertexBuffer       = caster.vertexBuffer;
        dc.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = caster.gpuBones.current;
        if (caster.skinned && caster.item && !BindPreparedSkinningOutput(*caster.item, dc)) {
            continue;
        }
        if (caster.skinned && caster.item && caster.item->Geometry().deformedVertexBuffer.IsValid()
            && !caster.skinningCB.IsValid()) {
            dc.deformationSource = caster.item->Geometry().skinningVertexBuffer;
        }
        dc.indexBuffer        = caster.indexBuffer;
        dc.indexCount         = caster.indexCount;
        dc.shader             = caster.shader;
        dc.pipelineState      = h.defaultPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        const bool alpha = caster.item && caster.item->material.alphaCutoff > 0.0f;
        const float windStrength = caster.item ? ReadShadowWindStrength(caster.item->material) : 0.0f;
        const bool maskedSurface = alpha || windStrength > 0.0f;
        if (windStrength > 0.0f) {
            dc.constantBuffers[cb::POSTPROC] = MeshletWindFrame(ctx);
        }
        if (caster.item) {
            const auto& material = caster.item->material;
            // 通常の影 PS は LOD 遷移時の画素破棄だけを行う。
            const bool depthOnly = !maskedSurface && !caster.skinned && caster.lodDither == 0.0f
                && ctx.settings.geometryDrawMode == GeometryDrawMode::CPU;
            if (depthOnly) {
                dc.pipelineState = GetOrCreateOpaqueShadowPSO(ctx.resources, material.doubleSided,
                    material.depthBias, material.depthBiasSlope);
            } else {
                dc.pipelineState = GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND,
                    material.doubleSided, material.depthBias, material.depthBiasSlope, false);
            }
        }
        if (maskedSurface) {
            batcher.Flush();
            const auto& material=caster.item->material;
            dc.shader=caster.skinningCB.IsValid() ? masked.shaders[2] : masked.shaders[0];
            if (!ctx.resources.Get(dc.shader) || !ctx.resources.Get(masked.material)) {
                continue;
            }
            if (!masked.hasMaterial || masked.lastMaterial!=material.gbufferParams) {
                maskedBatch.Flush();
                ctx.resources.Update(masked.material,material.gbufferParams.data(),material.gbufferParams.size());
                masked.lastMaterial=material.gbufferParams;
                masked.hasMaterial=true;
            }
            dc.constantBuffers[cb::MATERIAL]=masked.material;
            for (size_t i=0; i<material.textures.size(); ++i) {
                dc.textures[i]=material.textures[i];
            }
        } else {
            maskedBatch.Flush();
        }
        if (caster.skinningCB.IsValid() && !caster.gpuBones.current.IsValid()) {
            dc.constantBuffers[cb::SKINNING] = caster.skinningCB;
        }
        // VS スキニングの caster は b1 の world も使うが、束ねないので従来どおり載る。
        if (ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && caster.item) {
            renderer::DrawCall meshCall = dc;
            auto objectClusterView = clusterView;
            if (caster.skinned) {
                objectClusterView.skinDisplacement = caster.skinClusterDisplacement;
            }
            const auto meshPass = maskedSurface ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
            if (TryPrepareMeshletDraw(ctx.resources, ctx.info, ctx.resourceOps, viewProjection, caster.world,
                meshPass, *caster.item, caster.skinned, meshCall, true, false,
                !caster.staticCache && caster.lodDither == 0.0f ? &objectClusterView : nullptr)) {
                batcher.Flush();
                maskedBatch.Flush();
                ctx.resources.Update(h.objectCB, &objData, sizeof(objData));
                meshCall.constantBuffers[cb::OBJECT] = h.objectCB;
                SubmitMeshletDraw(ctx, meshCall, meshPass);
                batcher.InvalidateObjectConstants();
                maskedBatch.InvalidateObjectConstants();
                continue;
            }
        }
        if (maskedSurface) {
            maskedBatch.Add(dc,objData,caster.worldSphere);
        }
        else {
            batcher.Add(dc, objData, caster.worldSphere);
        }
    }
    batcher.Flush();
    maskedBatch.Flush();
}

} // namespace fbzz::renderer::shadow_detail
