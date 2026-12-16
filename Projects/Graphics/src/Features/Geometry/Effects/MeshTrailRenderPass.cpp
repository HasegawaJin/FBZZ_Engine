/// @file    MeshTrailRenderPass.cpp
/// @brief   抽出済みメッシュ残像の描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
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

void MeshTrailRenderPass::Setup(PassBuilder& builder) const
{
    // メッシュの残像 (動く物体の軌跡のコピー) は HDR バッファーへ重ねて描く。
    builder.ReadWrite(resname::HDR).SetAutoTarget(resname::HDR);
}

void MeshTrailRenderPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // メッシュの残像を 1 つずつ HDR バッファーへ描くパス。
    const ViewCore& core = in.core;
    auto& resources = core.Resources();
    const auto& common = in.common;
    const auto& trailResources = in.trail;
    if (!core.PassInputs().renderInputs) {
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

    core.Commands().SetRenderTarget(core.Res().Target(resname::HDR), resources);
    const ViewVisibility visibility = core.Visibility();
    for (const auto& input : core.PassInputs().renderInputs->View().meshTrails) {
        if (input.layer >= 32 || (core.CullingMask() & (1u << input.layer)) == 0) {
            continue;
        }
        ++out.stats.totalObjects;

        // 正の境界球がある残像だけにワールド空間のカリング余白を足す。
        const float paddedBoundsRadius = input.boundsRadius > 0.0f
            ? input.boundsRadius + std::max(in.culling.cullingBoundsPadding, 0.0f)
            : 0.0f;
        if (IsViewOccluded(visibility, input.boundsCenter, paddedBoundsRadius)) {
            ++out.stats.occlusionCulled;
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
        SubmitCounted(core, out, call);
    }
}

FBZZ_DEFINE_PASS_WITH(MeshTrailRenderPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
