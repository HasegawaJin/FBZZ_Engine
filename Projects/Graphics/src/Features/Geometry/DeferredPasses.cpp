/// @file    DeferredPasses.cpp
/// @brief   GBuffer・深度コピー・Deferred の Forward・透明・ライティングの各パスの名前・Setup・Run (描画の本体は Deferred*Pass.cpp)。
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

namespace {

/// @brief 透明パスの Setup の共通部分。
/// @param[in,out] builder 資源の読み書きの申告先。
/// @param[in] plan 透明パス 3 種が計画で読む部品。
/// @param[in] readsGBuffer GBuffer を SHADER_READ で読むか (滝は屈折しないので読まない)。
void DeclareTransparentReads(PassBuilder& builder, const ForwardTransparentPlan& plan, bool readsGBuffer)
{
    // 影・ライトクッキーを読み、HDR を読み書きすることを宣言する。GBuffer の深度が使えるときは、屈折や画面空間の遮蔽の読み取りも宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS)
           .ReadWrite(resname::HDR);
    if (plan.screenSpace.gbufferDepthReady) {
        if (readsGBuffer) {
            builder.Read(resname::GBUFFER, PassBuilder::Purpose::SHADER_READ);
        }
        DeclareScreenSpaceOcclusionReads(builder, plan.screenSpace, plan.contactShadow);
    }
    if (plan.water.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

/// @brief ライティングパス 2 種の Setup の共通部分 (反射の結果を読まない分)。
/// @param[in,out] builder 資源の読み書きの申告先。
/// @param[in] plan ライティングが計画で読む部品。
void DeclareLightingReads(PassBuilder& builder, const DeferredLightingPlan& plan)
{
    // GBuffer・影・ライトクッキーを読み、HDR を読み書きすることを宣言する。
    builder.Read(resname::GBUFFER).ReadWrite(resname::HDR)
           .Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    if (plan.water.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    DeclareScreenSpaceOcclusionReads(builder, plan.screenSpace, plan.contactShadow);
}

} // namespace

std::string_view GBufferPass::Name() const
{
    // Deferred 本経路の GBuffer パスの名前。
    return passname::DEFERRED_GBUFFER;
}

std::string_view DepthNormalPrepassPass::Name() const
{
    // Forward の深度・法線のプリパスの名前。
    return "DepthNormalPrepass";
}

void GBufferPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // このパスが読む資源と書く資源を、フレームの描画の組み立て (レンダーグラフ) へ宣言する。宣言に基づいて、パスの実行順や資源の状態遷移 (バリア) が決まる。
    // Deferred 本経路はライティングをしないので、法線・深度・roughness を書くだけ。GPU 遮蔽を使うときは Hi-Z と間接引数を読む。
    if (plan.gpuOcclusion.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_HIZ, PassBuilder::Purpose::SHADER_READ).Read(OCCLUSION_DRAW_ARGUMENTS)
               .ReadBlackboardIfWritten(bbkey::OCCLUSION_HIZ_BUFFER).ReadBlackboardIfWritten(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    builder.Write(resname::GBUFFER);
}

void GBufferPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // パスの実行。通常メッシュを描いたあと、繊維 (Fiber) の描画も行う。
    RecordGBufferPass(in, out);
    ExecuteFiberGBufferPass(GeometryDrawParts{in.core, in.view, in.environment, in.access, in.screenSpace}, out);
}

void DepthNormalPrepassPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // Forward のプリパスだけが影と Cookie を読む。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    if (plan.gpuOcclusion.gpuOcclusionEnabled) {
        // 間接引数は使わないが、遮蔽深度に描いた項目の列を GBuffer 描画の選別が読む。
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    builder.Write(resname::GBUFFER);
}

void DepthNormalPrepassPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // Forward の前段は ForwardOpaque と同じ物体を同じカメラで判定し直すので、カリング統計を数えない (数えると倍になる)。
    CullStatsRollback rollback(out);
    RecordGBufferPass(in, out);
    ExecuteFiberGBufferPass(GeometryDrawParts{in.core, in.view, in.environment, in.access, in.screenSpace}, out);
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

void DeferredForwardOpaquePass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // 影・ライトクッキーを読み、HDR を読み書きすることを宣言する。GPU 遮蔽や水の媒質を使うときは、その資源の読み取りも宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS)
           .ReadWrite(resname::HDR);
    if (plan.gpuOcclusion.gpuOcclusionEnabled) {
        builder.Read(OCCLUSION_DRAW_ARGUMENTS).ReadBlackboardIfWritten(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
        bbkey::DeclareOcclusionWorkspaceUse(builder);
    }
    if (plan.water.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void DeferredForwardOpaquePass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 不透明の Forward 描画を実行する。
    RecordDeferredForwardOpaque(in.Parts(), out);
}

void ForwardTransparentPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // 透明な物 (滝以外) の読み取りを宣言する。
    DeclareTransparentReads(builder, plan, true);
}

void ForwardTransparentPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 透明な物の描画を実行する。
    RecordForwardTransparency(in, out, false);
}

void DeferredForwardTransparentPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // Deferred 経路の透明な物 (滝以外) の読み取りを宣言する。
    DeclareTransparentReads(builder, plan, true);
}

void DeferredForwardTransparentPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 透明な物の描画を実行する。
    RecordForwardTransparency(in, out, false);
}

void WaterfallSurfacesPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // 滝は屈折しないので、GBuffer の読み取りは申告しない。
    DeclareTransparentReads(builder, plan, false);
}

void WaterfallSurfacesPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 滝の面だけを描く。
    RecordForwardTransparency(in, out, true);
}

void DeferredLightingPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // 共通の読み取りに加えて、反射の結果 (レイ・画面空間) を使う場合は、その読み取りも宣言する。
    DeclareLightingReads(builder, plan);
    const RenderScreenSpaceState& screenSpace = plan.screenSpace;
    if (screenSpace.externalReflectionPlanned) {
        builder.Read(resname::EXTERNAL_REFLECTION_RESULT, RenderResourceAccessPurpose::SHADER_READ)
               .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_DISPATCHED)
               .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_RESULT);
    }
    if (screenSpace.externalReflectionReconstructionPrepared) {
        builder.Read(resname::EXTERNAL_REFLECTION_RAW, RenderResourceAccessPurpose::SHADER_READ);
    }
    if (screenSpace.IsScreenFirstReflectionPlanned()) {
        builder.Read(resname::SSR_RESULT, RenderResourceAccessPurpose::SHADER_READ)
               .ReadBlackboardIfWritten(bbkey::SSR_DISPATCH_RECORDED)
               .WriteBlackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
    }
}

void DeferredLightingPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // ライティングを実行する。
    RecordDeferredLighting(in, out, false);
}

void ReflectionSourceLightingPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // 反射ソースは反射の合成前なので、反射の結果は読まない。
    DeclareLightingReads(builder, plan);
}

void ReflectionSourceLightingPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 反射合成前の照明を実行する。
    RecordDeferredLighting(in, out, true);
}

FBZZ_DEFINE_PASS_WITH(GBufferPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(DepthNormalPrepassPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(DeferredDepthCopyPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(DeferredForwardOpaquePass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(ForwardTransparentPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(DeferredForwardTransparentPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(WaterfallSurfacesPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(DeferredLightingPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(ReflectionSourceLightingPass, FBZZ_GRAPHICS_API);
}
