/// @file    MeshTrailRenderPass.cpp
/// @brief   抽出済みメッシュ残像の描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "../GeometryPipelineRequests.hpp"

namespace fbzz::renderer {

std::string_view MeshTrailRenderPass::Name() const
{
    // パスの名前。レンダーグラフとプロファイラーの表示に使われる。
    return "MeshTrail";
}

void MeshTrailRenderPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // メッシュの残像 (動く物体の軌跡のコピー) は HDR バッファーへ重ねて描く。
    builder.ReadWrite(resname::HDR).SetAutoTarget(resname::HDR);
}

void MeshTrailRenderPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 残像に使う PSO を、描画前に作らせる。
    if (!ctx.renderInputs || ctx.renderInputs->View().meshTrails.empty()) {
        return;
    }
    const auto& handles = ctx.handles;
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    if (!hdr.IsValid()) {
        return;
    }
    // 材質が専用のシェーダーを持つ残像は、その組み合わせを個別に要求する。
    for (const auto& input : ctx.renderInputs->View().meshTrails) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        const auto shader = input.shader.IsValid() ? input.shader
            : input.skinned ? handles.skinnedMeshTrailShader : handles.meshTrailShader;
        RequestDrawPipeline(sink, shader, input.doubleSided ? handles.meshTrailDoubleSidedPSO : handles.meshTrailPSO, hdr);
    }
}

void MeshTrailRenderPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // メッシュの残像を 1 つずつ HDR バッファーへ描くパス。
    auto& resources = ctx.resources;
    const auto& handles = ctx.handles;
    if (!ctx.renderInputs) {
        return;
    }

    // 残像の頂点形式と片面・両面のどちらにも対応できるよう、共有資源を先に確認する。
    const bool shadersReady = handles.meshTrailShader.IsValid() && handles.skinnedMeshTrailShader.IsValid();
    if (!shadersReady) {
        return;
    }
    const bool pipelineStatesReady = handles.meshTrailPSO.IsValid() && handles.meshTrailDoubleSidedPSO.IsValid();
    if (!pipelineStatesReady) {
        return;
    }

    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    for (const auto& input : ctx.renderInputs->View().meshTrails) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        ++out.statsTotalObjects;

        // 正の境界球がある残像だけにワールド空間のカリング余白を足す。
        const float paddedBoundsRadius = input.boundsRadius > 0.0f
            ? input.boundsRadius + std::max(ctx.cullingBoundsPadding, 0.0f)
            : 0.0f;
        if (IsViewOccluded(ctx, input.boundsCenter, paddedBoundsRadius)) {
            ++out.statsOcclusionCulled;
            continue;
        }

        // 共有のオブジェクト定数と、残像固有の色を描画直前に更新する。
        resources.Update(handles.objectCB, &input.object, sizeof(input.object));
        resources.Update(input.colorBuffer, &input.color, sizeof(input.color));

        DrawCall call;
        call.vertexBuffer = input.vertices;
        call.indexBuffer = input.indices;
        call.indexCount = input.indexCount;
        call.vertexCount = input.vertexCount;
        if (input.shader.IsValid()) {
            call.shader = input.shader;
        } else {
            call.shader = input.skinned ? handles.skinnedMeshTrailShader : handles.meshTrailShader;
        }
        call.pipelineState = input.doubleSided ? handles.meshTrailDoubleSidedPSO : handles.meshTrailPSO;
        call.layer = RenderLayer::TRANSPARENT_LAYER;
        call.constantBuffers[cb::CAMERA] = handles.frameCB;
        call.constantBuffers[cb::OBJECT] = handles.objectCB;
        call.constantBuffers[cb::MATERIAL] = input.material;
        call.constantBuffers[cb::MESHTRAIL] = input.colorBuffer;
        call.constantBuffers[cb::SKINNING] = input.skin;
        call.textures[srv::ALBEDO] = input.texture;
        SubmitCounted(ctx, out, call);
    }
}

} // namespace fbzz::renderer
