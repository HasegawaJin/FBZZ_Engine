/// @file    DecalPass.cpp
/// @brief   Deferred デカールパス
/// @author  Hasegawa Jin
/// @date    2026-08-23
/// @note /// @note 各 DecalComponent に対してフルスクリーントライアングルを 1 draw 発行する。
/// @note PS が深度バッファからワールド座標を復元し、デカール OBB 外のフラグメントを
/// @note discard することで表面への投影を実現する。
/// @note /// @note マテリアルは 2 経路ある:
/// @note materialPath 空  → 組み込み Decal.hlsl + コンポーネントの色・テクスチャ
/// @note materialPath 有り → .mat (render_path = "decal") のシェーダーとパラメータ
/// @note どちらの経路でも投影ボリューム・角度フェード・ライフタイムは b10 の
/// @note DecalConstants がエンジン側から埋める (DecalCommon.hlsli 参照)。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/Effects/DecalPass.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <algorithm>
namespace fbzz::renderer {
namespace {
bool ContainsLayer(uint32_t mask, uint32_t layer)
{
    return (mask & (1u << (layer & 31u))) != 0;
}
bool RenderDecalReceiverLayers(RenderPassContext& ctx, uint32_t markMask)
{
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    if (!h.decalMaskRT.IsValid() || !h.decalMaskShader.IsValid() ||
        !h.decalMaskPSO.IsValid() || !h.decalReceiverCB.IsValid()) {
        return false;
    }

    const auto depthTex = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::DECAL_DEPTH));
    if (!depthTex.IsValid()) {
        return false;
    }

    r.SetRenderTarget(h.decalMaskRT, resources);
    r.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    const auto& input = SceneInput(ctx);
    for (const auto& object : input.Objects()) {
        if (!MatchesView(ctx, object)) {
            continue;
        }
        const auto bounds = RenderBounds(ctx, object);
        if (IsViewOccluded(ctx, bounds.center, bounds.radius)) {
            continue;
        }
        const bool markStatic = !object.skinned && ContainsLayer(markMask, 9);
        bool staticSiblingMarked = false;
        if (object.skinned && ContainsLayer(markMask, 9)) {
            for (const auto& sibling : input.Objects()) {
                if (!sibling.skinned && sibling.sourceIndex == object.sourceIndex && MatchesView(ctx, sibling)) {
                    const auto& mesh = input.items[sibling.firstItem];
                    staticSiblingMarked = mesh.Geometry().vertexBuffer.IsValid() && mesh.Geometry().indexBuffer.IsValid();
                    break;
                }
            }
        }
        const bool markSkinned = object.skinned && !staticSiblingMarked &&
            h.decalMaskSkinnedShader.IsValid() && ContainsLayer(markMask, object.layer);
        if (!markStatic && !markSkinned) {
            continue;
        }
        auto constants = ObjectConstants(object);
        constants.objectParams.x = 0.0f;
        resources.Update(h.objectCB, &constants, sizeof(constants));
        DecalReceiverCB layerData{};
        const int receiverLayer = markStatic ? 9 : static_cast<int>(object.layer);
        layerData.layerEncoded = static_cast<float>((receiverLayer & 31) + 1);
        resources.Update(h.decalReceiverCB, &layerData, sizeof(layerData));
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!item.Geometry().vertexBuffer.IsValid() || !item.Geometry().indexBuffer.IsValid() || (object.skinned && !item.slotVisible)) {
                continue;
            }
            renderer::DrawCall dc;
            dc.vertexBuffer = object.skinned ? item.Geometry().skinningVertexBuffer : item.Geometry().vertexBuffer;
            dc.indexBuffer = item.Geometry().indexBuffer;
            dc.indexCount = item.Geometry().indexCount;
            dc.shader = object.skinned ? h.decalMaskSkinnedShader : h.decalMaskShader;
            dc.pipelineState = h.decalMaskPSO;
            dc.constantBuffers[cb::CAMERA] = h.frameCB;
            dc.constantBuffers[cb::OBJECT] = h.objectCB;
            if (object.skinned) {
                dc.constantBuffers[cb::SKINNING] = object.skinningPalette;
                BindGpuBonePalette(dc, object);
            }
            dc.constantBuffers[cb::DECAL] = h.decalReceiverCB;
            dc.textures[srv::DEPTH] = depthTex;
            r.Submit(dc, resources);
        }
    }
    return true;
}
}
void ExecuteDecalPass(RenderPassContext& ctx) {
    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    if (!ctx.renderInputs || !h.decalShader.IsValid() || !h.decalPSO.IsValid() || !h.decalCB.IsValid() || !h.decalMaterialCB.IsValid()) {
        return;
    }
    const auto depthTex = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::DECAL_DEPTH));
    if (!depthTex.IsValid()) {
        return;
    }
    std::vector<const RenderDecalInput*> pending;
    uint32_t alwaysReceive = ~0u;
    bool anyFiltered = false;
    for (const auto& input : ctx.renderInputs->View().decals) {
        if (!ContainsLayer(ctx.cullingMask, input.layer)) {
            continue;
        }
        ++ctx.statsTotalObjects;
        if (IsViewAabbOccluded(ctx, math::Matrix4::Inverse(input.projection.invDecalWorld),
                {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f})) {
            ++ctx.statsOcclusionCulled;
            continue;
        }
        if (input.projection.receiverLayerMask != ~0u) {
            alwaysReceive &= input.projection.receiverLayerMask;
            anyFiltered = true;
        }
        pending.push_back(&input);
    }
    std::stable_sort(pending.begin(), pending.end(), [](const auto* a, const auto* b) { return a->sortOrder < b->sortOrder; });
    const bool receiverBufferReady = anyFiltered && RenderDecalReceiverLayers(ctx, ~alwaysReceive);
    if (receiverBufferReady) {
        r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    }
    for (const auto* input : pending) {
        auto projection = input->projection;
        const bool filtered = receiverBufferReady && projection.receiverLayerMask != ~0u;
        projection.flags = filtered ? kDecalFlagReceiverFilter : 0u;
        resources.Update(h.decalCB, &projection, sizeof(projection));
        auto drawCall = input->binding;
        drawCall.vertexCount = 3;
        drawCall.constantBuffers[cb::CAMERA] = h.frameCB;
        drawCall.constantBuffers[cb::LIGHT] = h.lightCB;
        drawCall.constantBuffers[cb::DECAL] = h.decalCB;
        drawCall.textures[srv::DEPTH] = depthTex;
        if (filtered) {
            drawCall.textures[srv::DECAL_MASK] = resources.RenderTargets().GetColorTexture(h.decalMaskRT, 0);
        }
        if (!input->customMaterial) {
            resources.Update(h.decalMaterialCB, &input->material, sizeof(input->material));
        }
        else if (!input->materialParameters.empty()) {
            resources.Update(drawCall.constantBuffers[cb::MATERIAL], input->materialParameters.data(), input->materialParameters.size());
        }
        SubmitCounted(ctx, drawCall);
    }
}
void ExecuteDecalDepthCopyPass(RenderPassContext& ctx)
{
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    r.SetRenderTarget(ctx.Res().Target(resname::DECAL_DEPTH), resources);
    r.ClearDepth();
    if (!h.depthCopyShader.IsValid()) {
        return;
    }

    renderer::DrawCall dc;
    dc.shader        = h.depthCopyShader;
    dc.pipelineState = h.defaultPSO;
    dc.vertexCount   = 3;
    dc.textures[srv::DEPTH]   = ctx.isDeferred ? resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER))
                                      : resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    r.Submit(dc, resources);
}


void DecalDepthCopyPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    builder.Read(ctx.isDeferred ? resname::GBUFFER : resname::HDR).Write(resname::DECAL_DEPTH);
}

void DecalDepthCopyPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    RequestDrawPipeline(sink, ctx.handles.depthCopyShader, ctx.handles.defaultPSO,
                        ctx.resourceRegistry.Target(resname::DECAL_DEPTH));
}

void DecalDepthCopyPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteDecalDepthCopyPass(ctx);
}

void DecalPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Read(resname::DECAL_DEPTH).ReadWrite(resname::HDR);
}

void DecalPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.renderInputs) {
        return;
    }
    // 各デカールは自分の束縛 (組み込み Decal.hlsl または .mat のシェーダー) をそのまま描く。
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    for (const auto& input : ctx.renderInputs->View().decals) {
        RequestDrawPipeline(sink, input.binding.shader, input.binding.pipelineState, hdr);
    }
    // 受光レイヤーの絞り込みに使うマスクの書き込み (RenderDecalReceiverLayers)。
    const auto& h = ctx.handles;
    if (h.decalMaskRT.IsValid()) {
        RequestDrawPipeline(sink, h.decalMaskShader, h.decalMaskPSO, h.decalMaskRT);
        RequestDrawPipeline(sink, h.decalMaskSkinnedShader, h.decalMaskPSO, h.decalMaskRT);
    }
}

void DecalPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteDecalPass(ctx);
}
} // namespace fbzz::renderer
