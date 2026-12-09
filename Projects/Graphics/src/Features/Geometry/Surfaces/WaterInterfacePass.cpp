/// @file    WaterInterfacePass.cpp
/// @brief   画素ごとに手前の可視水面を記録する水面境界パス (WaterInterfacePass)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "WaterMediumViewState.hpp"
#include "WaterPatchDraw.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterInterfacePass.hpp>
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/View/Camera.hpp>
namespace fbzz::renderer {
void WaterInterfacePass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // 水面と水中の境界 (水面を下から見たときの面) を描くパスの、読む資源と書く資源を宣言する。水の媒質と境界の描画が計画されているときだけ有効。
    if (!ctx.waterMediumPlanned || !ctx.waterInterfacePlanned) {
        return;
    }
    builder.Read(resname::HDR).Read(resname::WATER_MEDIUM_ATLAS).Write(resname::WATER_INTERFACE)
           .ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED)
           .WriteBlackboard(bbkey::WATER_INTERFACE_INVALIDATED);
}

void WaterInterfacePass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 境界の描画に使う PSO を要求する。
    if (!ctx.waterMediumPlanned || !ctx.waterInterfacePlanned || !ctx.handles.waterInterfaceRT) {
        return;
    }
    const auto& handles = GetWaterDrawResources(ctx.resources);
    WaterDrawResources::RequestSurfacePipeline(sink, ctx, handles.interfaceShader, handles.interfacePSO,
        ctx.handles.waterInterfaceRT->Handle());
}

void WaterInterfacePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 入れ子で描画データが差し替えられても、このパスが使っている入力が無効にならないよう、持ち主を手元で握っておく。
    // A nested publication must not retire inputs still consumed by this invocation.
    const auto sceneOwner = ctx.renderInputs;
    if (!IsWaterMediumActive(ctx) || !IsWaterInterfaceActive(ctx) || !sceneOwner
        || ctx.handles.waterMediumBodies.empty() || !ctx.handles.waterInterfaceRT
        || !ctx.handles.waterInterfaceRT->IsValid()) {
        return;
    }

    const auto& handles = GetWaterDrawResources(ctx.resources);
    // 必要なシェーダー・PSO・媒質の表・アトラス・シーン深度が無ければ、描けないので、結果を「無効」として記録して終わる。
    if (!handles.interfaceShader.IsValid() || !handles.interfacePSO.IsValid()) {
        ctx.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED) = true;
        return;
    }
    const auto& atlasTarget = ctx.Res().Target(resname::WATER_MEDIUM_ATLAS);
    const auto atlasTexture = ctx.resources.RenderTargets().GetColorTexture(atlasTarget, 0);
    const auto sceneDepth = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    if (!ctx.handles.waterMediumTable.IsValid() || !atlasTexture.IsValid() || !sceneDepth.IsValid()) {
        ctx.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED) = true;
        return;
    }

    // 描き込み先を境界のテクスチャにして、色と深度を消去する。続いて、水面用のカメラ定数を書く。
    ctx.commands.SetRenderTarget(*ctx.handles.waterInterfaceRT, ctx.resources);
    ctx.commands.SetViewport(0, 0, ctx.width, ctx.height);
    ctx.commands.Clear({0.0f, 0.0f, 0.0f, 0.0f});
    ctx.commands.ClearDepth();
    handles.UpdateCamera(ctx);
    // 水の領域 (body) ごとに描く。現在のビューのレイヤーに入っていない水は飛ばす。
    for (uint32_t bodyIndex = 0; bodyIndex < ctx.handles.waterMediumBodies.size(); ++bodyIndex) {
        const auto& body = ctx.handles.waterMediumBodies[bodyIndex];
        if (body.waterInputIndex >= sceneOwner->View().water.size()) {
            continue;
        }
        const auto& input = sceneOwner->View().water[body.waterInputIndex];
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }

        // この水域に水平線でつながる川の媒質の情報を求める。
        const auto linkedRivers = WaterMediumViewState(ctx).ResolveHorizonRiverMedia(input, *sceneOwner);
        const bool connectedOcean = input.farOceanEnabled && input.constants.horizonWaveSeams.front().w > 0.0f;
        // 水面のパッチ (区画) ごとの描画を、コールバックで受け取る。定数に領域の番号 (1 から始まる) を入れて、シェーダーが、どの領域の境界かを区別できるようにする。
        VisitWaterPatchDraws(input, ctx, out, {.countStatistics = connectedOcean, .viewportHeight = ctx.height},
            [&](auto vertexBuffer, const WaterRasterIndices& indices, WaterCB cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw&) {
                cb.farOceanParams.w = static_cast<float>(bodyIndex + 1u);
                cb.horizonLinkedRiverMedia = linkedRivers;
                ctx.resources.Update(handles.waterCB, &cb, sizeof(cb));
                // 描画コールを組み立てる。頂点・インデックス・インスタンス、PSO、カメラと水の定数、媒質の表、泡・ノイズ・シーン深度・さざ波・媒質のアトラス・流速場のテクスチャを結び付けて提出する。
                renderer::DrawCall call;
                call.vertexBuffer = vertexBuffer;
                indices.Apply(call);
                call.instanceBuffer = instanceBuffer;
                call.instanceCount = instanceCount;
                call.shader = handles.interfaceShader;
                call.pipelineState = handles.interfacePSO;
                call.constantBuffers[cb::CAMERA] = handles.cameraCB;
                call.constantBuffers[cb::WATER] = handles.waterCB;
                call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
                call.textures[srv::WATER_FOAM] = input.foam;
                call.textures[srv::WATER_DETAIL_NOISE] = input.detailNoise;
                call.textures[srv::WATER_SCENE_DEPTH] = sceneDepth;
                call.textures[srv::WATER_RIPPLE] = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
                call.textures[srv::WATER_MEDIUM_ATLAS] = atlasTexture;
                call.textures[srv::VELOCITY_FIELD] = input.velocityField;
                ctx.commands.Submit(call, ctx.resources);
            });
    }
}
}
