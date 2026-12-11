/// @file    DeferredPasses.cpp
/// @brief   GBuffer・深度コピー・Deferred の Forward・透明・ライティングの各パスの名前・Setup・Execute (描画の本体は Deferred*Pass.cpp)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "DeferredPassInternal.hpp"
#include "RenderScenePassHelpers.hpp"
#include "Lighting/StencilShadowVolume.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/CameraClear.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/DeferredDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <optional>
#include <tuple>

namespace fbzz::renderer {

std::string_view GBufferPass::Name() const
{
    // パスの名前を返す。Forward の深度・法線のプリパスと、Deferred の GBuffer パスで、同じクラスを使い分けている。
    return m_mode == GBufferPassMode::DepthNormalPrepass ? "DepthNormalPrepass" : passname::DEFERRED_GBUFFER;
}

void GBufferPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // このパスが読む資源と書く資源を、フレームの描画の組み立て (レンダーグラフ) へ宣言する。宣言に基づいて、パスの実行順や資源の状態遷移 (バリア) が決まる。
    // Forward のプリパスだけが影と Cookie を読む。Deferred 本経路は
    // ライティングをしないので、法線・深度・roughness を書くだけ。
    if (m_mode == GBufferPassMode::DepthNormalPrepass) {
        builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
        if (ctx.gpuOcclusionEnabled) {
            // 間接引数は使わないが、遮蔽深度に描いた項目の列を GBuffer 描画の選別が読む。
            bbkey::DeclareOcclusionWorkspaceUse(builder);
        }
    }
    else if (ctx.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_HIZ, PassBuilder::Purpose::SHADER_READ).Read(OCCLUSION_DRAW_ARGUMENTS)
               .ReadBlackboardIfWritten(bbkey::OCCLUSION_HIZ_BUFFER).ReadBlackboardIfWritten(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    // どちらの場合も GBuffer へ書き込む。
    builder.Write(resname::GBUFFER);
}

void GBufferPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // パスの実行。通常メッシュを描いたあと、繊維 (Fiber) の描画も行う。
    // Forward の前段は ForwardOpaque と同じ物体を同じカメラで判定し直すので、カリング統計を数えない (数えると倍になる)。
    std::optional<CullStatsRollback> rollback;
    if (m_mode == GBufferPassMode::DepthNormalPrepass) {
        rollback.emplace(out);
    }
    ExecuteGBufferPass(ctx, out);
    ExecuteFiberGBufferPass(GeometryDrawParts{ctx}, out);
}

void DeferredDepthCopyPass::Setup(PassBuilder& builder) const
{
    // GBuffer を読み、HDR へ書くことを宣言する。
    builder.Read(resname::GBUFFER).Write(resname::HDR);
}

void DeferredDepthCopyPass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // 深度の複写を実行する。
    ExecuteDeferredDepthCopyPass(in.core, in.common);
}

FBZZ_DEFINE_PASS_WITH(DeferredDepthCopyPass, FBZZ_GRAPHICS_API);

void DeferredForwardOpaquePass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // 影・ライトクッキーを読み、HDR を読み書きすることを宣言する。GPU 遮蔽や水の媒質を使うときは、その資源の読み取りも宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS)
           .ReadWrite(resname::HDR);
    if (ctx.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_DRAW_ARGUMENTS).ReadBlackboardIfWritten(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void DeferredForwardOpaquePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 不透明の Forward 描画を実行する。
    ExecuteDeferredForwardOpaquePass(ctx, out);
}

void ForwardTransparentPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // 影・ライトクッキーを読み、HDR を読み書きすることを宣言する。GBuffer の深度が使えるときは、屈折や画面空間の遮蔽の読み取りも宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS)
           .ReadWrite(resname::HDR);
    if (ctx.gbufferDepthReady) {
        if (!m_waterfalls) {
            builder.Read(resname::GBUFFER, PassBuilder::Purpose::SHADER_READ);
        }
        DeclareScreenSpaceOcclusionReads(builder, ctx);
    }
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void ForwardTransparentPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 透明な物の描画を実行する。
    ExecuteForwardTransparency(ctx, out, m_waterfalls);
}

void DeferredLightingPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // GBuffer・影・ライトクッキーを読み、HDR を読み書きすることを宣言する。反射の結果 (レイ・画面空間) を使う場合は、その読み取りも宣言する。
    builder.Read(resname::GBUFFER).ReadWrite(resname::HDR)
           .Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    DeclareScreenSpaceOcclusionReads(builder, ctx);
    if (!m_reflectionSource && ctx.externalReflectionPlanned) {
        builder.Read(resname::EXTERNAL_REFLECTION_RESULT, RenderResourceAccessPurpose::SHADER_READ)
               .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_DISPATCHED)
               .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_RESULT);
    }
    if (!m_reflectionSource && ctx.externalReflectionReconstructionPrepared) {
        builder.Read(resname::EXTERNAL_REFLECTION_RAW, RenderResourceAccessPurpose::SHADER_READ);
    }
    if (!m_reflectionSource && ctx.IsScreenFirstReflectionPlanned()) {
        builder.Read(resname::SSR_RESULT, RenderResourceAccessPurpose::SHADER_READ)
               .ReadBlackboardIfWritten(bbkey::SSR_DISPATCH_RECORDED)
               .WriteBlackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
    }
}

void DeferredLightingPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // ライティングを実行する。
    ExecuteDeferredLightingPass(ctx, out, m_reflectionSource);
}
}
