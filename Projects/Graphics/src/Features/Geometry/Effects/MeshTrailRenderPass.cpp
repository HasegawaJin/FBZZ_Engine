/// @file    MeshTrailRenderPass.cpp
/// @brief   抽出済みメッシュ残像の描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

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

void MeshTrailRenderPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // メッシュの残像を 1 つずつ HDR バッファーへ描くパス。
    auto& resources = ctx.resources;
    const auto& common = ReadPart<CommonRenderResources>(ctx);
    const auto& trailResources = ReadPart<TrailResources>(ctx);
    if (!ctx.renderInputs) {
        return;
    }

    // 残像の頂点形式と片面・両面のどちらにも対応できるよう、共有資源を先に確認する。
    const bool shadersReady = trailResources.meshTrailShader.IsValid() && trailResources.skinnedMeshTrailShader.IsValid();
    if (!shadersReady) {
        return;
    }
    const bool pipelineStatesReady = trailResources.meshTrailPSO.IsValid() && trailResources.meshTrailDoubleSidedPSO.IsValid();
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
        if (IsViewOccluded(ViewVisibility{ctx}, input.boundsCenter, paddedBoundsRadius)) {
            ++out.statsOcclusionCulled;
            continue;
        }

        // 共有のオブジェクト定数と、残像固有の色を描画直前に更新する。
        resources.Update(common.objectCB, &input.object, sizeof(input.object));
        resources.Update(input.colorBuffer, &input.color, sizeof(input.color));

        DrawCall call;
        call.vertexBuffer = input.vertices;
        call.indexBuffer = input.indices;
        call.indexCount = input.indexCount;
        call.vertexCount = input.vertexCount;
        if (input.shader.IsValid()) {
            call.shader = input.shader;
        } else {
            call.shader = input.skinned ? trailResources.skinnedMeshTrailShader : trailResources.meshTrailShader;
        }
        call.pipelineState = input.doubleSided ? trailResources.meshTrailDoubleSidedPSO : trailResources.meshTrailPSO;
        call.layer = RenderLayer::TRANSPARENT_LAYER;
        call.constantBuffers[cb::CAMERA] = common.frameCB;
        call.constantBuffers[cb::OBJECT] = common.objectCB;
        call.constantBuffers[cb::MATERIAL] = input.material;
        call.constantBuffers[cb::MESHTRAIL] = input.colorBuffer;
        call.constantBuffers[cb::SKINNING] = input.skin;
        call.textures[srv::ALBEDO] = input.texture;
        SubmitCounted(ViewCore{ctx}, out, call);
    }
}

} // namespace fbzz::renderer
