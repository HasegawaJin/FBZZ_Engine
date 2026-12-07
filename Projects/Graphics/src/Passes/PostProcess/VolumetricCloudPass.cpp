/// @file    VolumetricCloudPass.cpp
/// @brief   VolumetricCloudComponent をレイマーチして HDR へ合成する。
/// @author  Hasegawa Jin
/// @date    2026-07-01

/// @note 事前ベイクした 3D ノイズ (Shape + Detail / CloudNoiseBake) を使う本格ボリューメトリック雲。
/// @note 太陽方向ライトマーチのセルフシャドウ + 空白スキップで負荷を抑える。レンダー解像度は
/// @note kCloudResShift で Full/Half を切り替える (既定 Full)。
#include <Graphics/Pipeline/Resources/CommonRenderResources.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include "../Geometry/GeometryPipelineRequests.hpp"
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>

namespace fbzz::renderer {

namespace {

/// @brief 雲の深度コピー先の記述子。作成 (Ensure) と PSO の要求が同じ値を使う。
constexpr RenderTargetDesc CLOUD_DEPTH_DESC = CameraDepthTargetDesc(0);
/// @brief 雲の散乱結果の記述子。作成 (Ensure) と PSO の要求が同じ値を使う。
constexpr RenderTargetDesc CLOUD_COLOR_DESC{1, Format::RGBA16F, true, false};

} // namespace

bool UpdateVolumetricCloudConstants(RenderPassContext& ctx)
{
    if (!ctx.handles.volumetricCloudCB.IsValid()) {
        return false;
    }
    const auto& environment = ctx.Environment();
    ctx.resources.Update(ctx.handles.volumetricCloudCB, &environment.cloud, sizeof(environment.cloud));
    return environment.cloudEnabled;
}

void ExecuteVolumetricCloudPass(RenderPassContext& ctx)
{
    if (!UpdateVolumetricCloudConstants(ctx)
        || !ctx.handles.volumetricCloudShader.IsValid()
        || !ctx.handles.cloudUpscaleShader.IsValid()
        || !ctx.handles.volumetricCloudPremultipliedPSO.IsValid()) {
        return;
    }


    // レイ終端判定の depth は専用 RT へコピーしてから t7 で SRV として読む。hdrRT を同時に
    // RTV/DSV としても使う Forward では、同じ depth を t7 で直接読むと DX11 で競合する。
    // GBuffer depth には地形が含まれないため使わず、常に hdrRT の depth (全不透明込み) を使う。
    auto& depthCopyShader = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().depthCopyShader;
    if (!ctx.resources.Get(depthCopyShader)) {
        depthCopyShader = ctx.resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    }
    // 作業 RT はビューが持つ (理由は AtmospherePassHandles::cloudRT を参照)。
    if (!ctx.handles.cloudRT || !ctx.handles.cloudDepthRT) {
        return;
    }
    renderer::SizedRenderTarget& cloudDepthRT = *ctx.handles.cloudDepthRT;
    renderer::SizedRenderTarget& cloudRT      = *ctx.handles.cloudRT;
    (void)cloudDepthRT.Ensure(ctx.resources, ctx.width, ctx.height, CLOUD_DEPTH_DESC);
    ctx.renderer.SetRenderTarget(cloudDepthRT, ctx.resources);
    ctx.renderer.ClearDepth();
    if (depthCopyShader.IsValid()) {
        renderer::DrawCall depthDC;
        depthDC.shader = depthCopyShader;
        depthDC.pipelineState = ctx.handles.defaultPSO;
        depthDC.vertexCount = 3;
        depthDC.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
        ctx.renderer.Submit(depthDC, ctx.resources);
    }

    // 雲のレンダー解像度。0=フル解像度(くっきり), 1=ハーフ(高速・描画ピクセル 1/4)。
    // オフスクリーン RT(RGBA16F) に scatter.rgb + alpha を描き、後段でフル解像度へアップスケール合成する。
    // フル解像度時は 1:1 サンプル(ピクセル中心)になるため無損失。
    const uint32_t kCloudResShift = ctx.Environment().cloudHalfResolution ? 1u : 0u;
    const uint32_t cloudW = (ctx.width  >> kCloudResShift) < 1u ? 1u : (ctx.width  >> kCloudResShift);
    const uint32_t cloudH = (ctx.height >> kCloudResShift) < 1u ? 1u : (ctx.height >> kCloudResShift);
    (void)cloudRT.Ensure(ctx.resources, cloudW, cloudH, CLOUD_COLOR_DESC);

    // 1) レイマーチをオフスクリーン RT へ描く (OPAQUE 書き込み・深度オフ)。
    // SetRenderTarget が RT サイズへビューポートを自動調整するため解像度に依らず同じ UV で走る。
    ctx.renderer.SetRenderTarget(cloudRT, ctx.resources);
    ctx.renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });

    renderer::DrawCall dc;
    dc.shader = ctx.handles.volumetricCloudShader;
    // OPAQUE / DEPTH_OFF (オフスクリーン書き込み)
    dc.pipelineState = ctx.handles.postprocPSO;
    dc.vertexCount = 3;
    dc.constantBuffers[cb::CAMERA] = ctx.handles.frameCB;
    dc.constantBuffers[cb::VOLUMETRIC_CLOUD] = ctx.handles.volumetricCloudCB;
    dc.constantBuffers[cb::LIGHT] = ctx.handles.lightCB;
    dc.textures[srv::DEPTH]  = ctx.resources.RenderTargets().GetDepthTexture(cloudDepthRT);
    // TEX_CLOUD_SHAPE
    dc.textures[srv::CLOUD_SHAPE] = ctx.handles.cloudShapeTex;
    // TEX_CLOUD_DETAIL
    dc.textures[srv::CLOUD_DETAIL] = ctx.handles.cloudDetailTex;
    ctx.renderer.Submit(dc, ctx.resources);

    // 2) フル解像度 HDR へアップスケールし ALPHA_BLEND 合成する。
    // フル解像度時(kCloudResShift=0)は 1:1 サンプルで無損失、ハーフ時はバイリニア拡大。
    ctx.renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);

    renderer::DrawCall up;
    up.shader = ctx.handles.cloudUpscaleShader;
    // PREMULTIPLIED / DEPTH_OFF
    up.pipelineState = ctx.handles.volumetricCloudPremultipliedPSO;
    up.vertexCount = 3;
    up.textures[srv::CLOUD_HALF] = ctx.resources.RenderTargets().GetColorTexture(cloudRT);
    ctx.renderer.Submit(up, ctx.resources);
}


std::string_view VolumetricCloudPass::Name() const { return "VolumetricCloud"; }

void VolumetricCloudPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.ReadWrite(resname::HDR);
}

void VolumetricCloudPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    const auto& h = ctx.handles;
    // フル解像度 HDR へのアップスケール合成。描画先は常にグラフの HDR。
    RequestDrawPipeline(sink, h.cloudUpscaleShader, h.volumetricCloudPremultipliedPSO, ctx.resourceRegistry.Target(resname::HDR));

    // 作業用の 2 枚はビューが持つ描画ターゲットで、最初の Execute の Ensure まで存在しない。
    // 資源を引かず、Ensure と同じ記述子から描画先の構成を明示して、初回フレームから要求する。
    auto& depthCopyShader = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().depthCopyShader;
    if (!ctx.resources.Get(depthCopyShader)) {
        depthCopyShader = ctx.resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
    }
    PipelineRequest depthCopy;
    depthCopy.shader = depthCopyShader;
    depthCopy.pipelineState = h.defaultPSO;
    depthCopy.layout = PipelineTargetLayout::FromDesc(CLOUD_DEPTH_DESC);
    sink.Add(depthCopy);

    PipelineRequest march;
    march.shader = h.volumetricCloudShader;
    march.pipelineState = h.postprocPSO;
    march.layout = PipelineTargetLayout::FromDesc(CLOUD_COLOR_DESC);
    sink.Add(march);
}

void VolumetricCloudPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteVolumetricCloudPass(ctx);
}

} // namespace fbzz::renderer
