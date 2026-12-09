/// @file    WaterMediumAtlasPass.cpp
/// @brief   水面の波と深度の共通データを、ビュー専用の RGBA32F アトラスへ書き込むパス (WaterMediumAtlasPass)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "WaterMediumViewState.hpp"
#include "WaterPatchDraw.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterMediumAtlasPass.hpp>
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::renderer {
void WaterMediumAtlasPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // 水中の媒質のアトラス (水域ごとの水中の情報を、1 枚のテクスチャへ区画に分けて並べた物) を書くことを宣言する。
    if (ctx.waterMediumPlanned) {
        builder.Write(resname::WATER_MEDIUM_ATLAS)
               .WriteBlackboard(bbkey::WATER_MEDIUM_INVALIDATED)
               .WriteBlackboard(bbkey::WATER_INTERFACE_INVALIDATED);
    }
}

void WaterMediumAtlasPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // アトラスを描く PSO を要求する。
    if (!ctx.waterMediumPlanned || !ctx.handles.waterMediumAtlasRT) {
        return;
    }
    const auto& handles = GetWaterDrawResources(ctx.resources);
    WaterDrawResources::RequestSurfacePipeline(sink, ctx, handles.mediumAtlasShader, handles.mediumAtlasPSO,
        ctx.handles.waterMediumAtlasRT->Handle());
}

namespace {

// 水域の箱の 8 つの角をワールド空間へ変換し、高さ (Y) の最小・最大を求める。アトラス用のカメラの位置と奥行きを決めるため。
// 値が有限でない (壊れた箱) ときは false を返す。
bool ComputeWorldHeightRange(const RenderWaterInput& input, float& worldMinY, float& worldMaxY)
{
    worldMinY = std::numeric_limits<float>::max();
    worldMaxY = std::numeric_limits<float>::lowest();
    for (uint32_t corner = 0u; corner < 8u; ++corner) {
        const math::Vector3 local{
            (corner & 1u) != 0u ? input.aabbMax.x : input.aabbMin.x,
            (corner & 2u) != 0u ? input.aabbMax.y : input.aabbMin.y,
            (corner & 4u) != 0u ? input.aabbMax.z : input.aabbMin.z
        };
        const math::Vector4 world = input.constants.worldMatrix * math::Vector4{local.x, local.y, local.z, 1.0f};
        worldMinY = (std::min)(worldMinY, world.y);
        worldMaxY = (std::max)(worldMaxY, world.y);
    }
    return std::isfinite(worldMinY) && std::isfinite(worldMaxY) && worldMaxY >= worldMinY;
}

// アトラス用のカメラを作る。水域の中央の、水面より少し下に置き、真上を向けた平行投影 (遠近感の無い投影) にする。水域の XZ の範囲がちょうど画面になるように、高さと縦横比を決める。
Camera BuildAtlasCamera(const RenderPassHandles::WaterMediumViewBody& body, float verticalMargin, float worldMinY, float worldMaxY)
{
    const float spanX = body.worldBoundsXZ.z - body.worldBoundsXZ.x;
    const float spanZ = body.worldBoundsXZ.w - body.worldBoundsXZ.y;
    const float verticalPadding = (std::max)(verticalMargin, 0.0f) + 1.0f;
    Camera atlasCamera;
    atlasCamera.m_position = {
        0.5f * (body.worldBoundsXZ.x + body.worldBoundsXZ.z),
        worldMinY - verticalPadding,
        0.5f * (body.worldBoundsXZ.y + body.worldBoundsXZ.w)
    };
    atlasCamera.m_rotation = math::Quaternion::LookRotation(
        {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f});
    atlasCamera.m_projection = ProjectionMode::Orthographic;
    atlasCamera.m_orthoHeight = spanZ;
    atlasCamera.m_aspect = spanX / spanZ;
    atlasCamera.m_near = 0.01f;
    atlasCamera.m_far = (worldMaxY - worldMinY) + verticalPadding * 2.0f + 0.1f;
    return atlasCamera;
}

/// @brief アトラスの 1 つのタイルへ描く水域の情報。
struct AtlasTileJob {
    const RenderPassHandles::WaterMediumViewBody& body; ///< 描く水域 (タイルの位置と XZ の範囲)。
    const RenderWaterInput& input; ///< 水域の描画入力。
    uint32_t bodyIndex = 0u; ///< 媒質表での水域の番号 (0 始まり)。
    uint32_t tileResolution = 0u; ///< タイル 1 枚の辺の長さ [px]。
};

// 1 つの水域をアトラスのタイルへ描く。アトラス用のカメラとキャプチャ設定 (水域の番号と水深の上限) を書き、描画範囲 (ビューポート) をその水域のタイルに絞って、水面のパッチを描く。
void DrawWaterBodyTile(const RenderViewInputs& ctx, RenderPassOutputs& out, const WaterDrawResources& handles,
                       const AtlasTileJob& job, float worldMinY, float worldMaxY)
{
    const auto& body = job.body;
    const auto& input = job.input;
    Camera atlasCamera = BuildAtlasCamera(body, input.margin.vertical, worldMinY, worldMaxY);
    handles.UpdateCamera(ctx, &atlasCamera);
    // アトラスの書き込みの設定 (水域の番号と、水深の上限) を定数バッファへ書き、描画範囲 (ビューポート) をその水域のタイルに絞る。
    const math::Vector4 capture{static_cast<float>(job.bodyIndex + 1u),
        (std::max)(input.medium.depthLimit, 0.0f), 0.0f, 0.0f};
    ctx.resources.Update(handles.mediumCaptureCB, &capture, sizeof(capture));
    ctx.commands.SetViewport(body.tileX * job.tileResolution, body.tileY * job.tileResolution,
        job.tileResolution, job.tileResolution);

    const bool connectedOcean = input.farOceanEnabled && input.constants.horizonWaveSeams.front().w > 0.0f;
    // 水面のパッチ (区画) ごとの描画を受け取り、描画コールを組み立てて提出する。カメラはアトラス用のものを使う。
    VisitWaterPatchDraws(input, ctx, out,
        {.countStatistics = connectedOcean, .cameraOverride = &atlasCamera, .viewportHeight = ctx.height, .lodCameraOverride = &ctx.camera},
        [&](auto vertexBuffer, const WaterRasterIndices& indices, const WaterCB& cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw&) {
            ctx.resources.Update(handles.waterCB, &cb, sizeof(cb));
            renderer::DrawCall call;
            call.vertexBuffer = vertexBuffer;
            indices.Apply(call);
            call.instanceBuffer = instanceBuffer;
            call.instanceCount = instanceCount;
            call.shader = handles.mediumAtlasShader;
            call.pipelineState = handles.mediumAtlasPSO;
            call.constantBuffers[cb::CAMERA] = handles.cameraCB;
            call.constantBuffers[cb::WATER] = handles.waterCB;
            call.constantBuffers[cb::WATER_MEDIUM_CAPTURE] = handles.mediumCaptureCB;
            call.textures[srv::WATER_FOAM] = input.foam;
            call.textures[srv::WATER_DETAIL_NOISE] = input.detailNoise;
            call.textures[srv::WATER_RIPPLE] = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
            call.textures[srv::VELOCITY_FIELD] = input.velocityField;
            ctx.commands.Submit(call, ctx.resources);
        });
}

} // namespace

void WaterMediumAtlasPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 資源の取得や提出のコールバックが、描画データを差し替えることがある。この呼び出しの入力が消えないよう、持ち主を手元で握っておく。
    // 後のパスが、アトラスを読んで、水中を通る光の吸収や濁りを求める。
    // Resource and Submit callbacks may replace the context publication; keep this invocation's immutable inputs alive.
    const auto sceneOwner = ctx.renderInputs;
    if (!ctx.waterMediumPlanned || !sceneOwner) {
        return;
    }
    // 必要な資源 (水域の一覧・アトラス・媒質の表・シェーダー) が無ければ、媒質の状態を「無効」にして終わる。
    if (ctx.handles.waterMediumBodies.empty() || !ctx.handles.waterMediumAtlasRT
        || !ctx.handles.waterMediumAtlasRT->IsValid() || !ctx.handles.waterMediumTable.IsValid()
        || !ctx.resources.Get(ctx.handles.waterMediumTable))
    {
        WaterMediumViewState(ctx).Invalidate();
        return;
    }

    const auto& handles = GetWaterDrawResources(ctx.resources);
    if (!handles.mediumAtlasShader.IsValid() || !handles.mediumAtlasPSO.IsValid()) {
        WaterMediumViewState(ctx).Invalidate();
        return;
    }

    // 描き込み先をアトラスにして、色と深度を消去する。
    ctx.commands.SetRenderTarget(*ctx.handles.waterMediumAtlasRT, ctx.resources);
    ctx.commands.Clear({0.0f, 0.0f, 0.0f, 0.0f});
    ctx.commands.ClearDepth();
    const uint32_t tileResolution = ctx.handles.waterMediumTileResolution;
    if (tileResolution == 0u) {
        WaterMediumViewState(ctx).Invalidate();
        return;
    }

    // 水域ごとに処理する。水域の XZ の範囲が小さすぎる場合は、描かない。
    for (uint32_t bodyIndex = 0; bodyIndex < ctx.handles.waterMediumBodies.size(); ++bodyIndex) {
        const auto& body = ctx.handles.waterMediumBodies[bodyIndex];
        if (body.waterInputIndex >= sceneOwner->View().water.size()) {
            WaterMediumViewState(ctx).Invalidate();
            return;
        }
        const auto& input = sceneOwner->View().water[body.waterInputIndex];
        const float spanX = body.worldBoundsXZ.z - body.worldBoundsXZ.x;
        const float spanZ = body.worldBoundsXZ.w - body.worldBoundsXZ.y;
        if (!(spanX > 1.0e-4f) || !(spanZ > 1.0e-4f)) {
            WaterMediumViewState(ctx).DisableExclusionOwner(body.waterInputIndex);
            continue;
        }

        float worldMinY = 0.0f;
        float worldMaxY = 0.0f;
        if (!ComputeWorldHeightRange(input, worldMinY, worldMaxY)) {
            WaterMediumViewState(ctx).DisableExclusionOwner(body.waterInputIndex);
            continue;
        }
        DrawWaterBodyTile(ctx, out, handles, {body, input, bodyIndex, tileResolution}, worldMinY, worldMaxY);
    }
    // ビューポートを元の画面全体へ戻す。
    ctx.commands.SetViewport(0, 0, ctx.width, ctx.height);
}
}
