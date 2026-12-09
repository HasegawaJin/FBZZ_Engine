/// @file    SkyPass.cpp
/// @brief   スカイドーム描画。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyPass.hpp>
#include <Graphics/Features/Geometry/Lighting/SunMoonPass.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../../SkyAtmosphereConstants.hpp"
#include "../GeometryPipelineRequests.hpp"

namespace fbzz::renderer {

void ExecuteSkyPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // スカイドーム (空を描いた半球) をメインの画面へ描くパス。不透明な物体を描いた後に呼ばれ、物体が描かれていない画素だけに空を描く。
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    // 空のシェーダーかメッシュが無ければ何もしない。
    if (!h.skyShader.IsValid() || !h.skyVB.IsValid() || !h.skyIB.IsValid()) {
        return;
    }

    // 空の設定があるときだけ描く。まず露出・時間のポストプロセス定数と、大気の定数を更新する。
    if (const auto& sky = ctx.Environment().sky) {
        PostProcCB skyPostData{};
        skyPostData.exposure = 1.0f;
        skyPostData.time     = ctx.time;
        resources.Update(h.postprocCB, &skyPostData, sizeof(PostProcCB));

        const auto atmData = MakeSkyAtmosphereConstants(&*sky);
        resources.Update(h.atmosphereCB, &atmData, sizeof(AtmosphereCB));

        // ドームの描画命令。球のメッシュ・空のシェーダー・PSO と、カメラ・ライト・ポストプロセス・大気の定数を指定する。
        renderer::DrawCall dc;
        dc.vertexBuffer       = h.skyVB;
        dc.indexBuffer        = h.skyIB;
        dc.indexCount         = h.skyIndexCount;
        dc.shader             = h.skyShader;
        dc.pipelineState      = h.skyPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        dc.constantBuffers[cb::LIGHT] = h.lightCB;
        dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
        dc.constantBuffers[cb::ATMOSPHERE] = h.atmosphereCB;
        SubmitCounted(ctx, out, dc);
    }
}

void ExecuteSunMoonPass(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 太陽・月・星を空へ重ねて描くパス。加算ブレンド (今ある色へ足す) で描く。
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    if (!h.sunMoonShader.IsValid() || !h.skyVB.IsValid() || !h.skyIB.IsValid()) {
        return;
    }

    const auto& environment = ctx.Environment();
    // 太陽と月の設定があるときだけ描く。通常の空の大気定数を元に、太陽の円盤の強さ・月の有無や大きさ・明るさ・星の明るさ・月の色を上書きして書き込む。
    if (const auto& sunMoon = environment.sunMoon) {
        const auto skyData = MakeSkyAtmosphereConstants(environment.sky ? &*environment.sky : nullptr);
        auto atmData = skyData;
        atmData.sunIntensity          = sunMoon->sunEnabled ? sunMoon->sunDiskIntensity : 0.0f;
        atmData.moonEnabled           = sunMoon->moonEnabled ? 1.0f : 0.0f;
        atmData.moonSize              = sunMoon->moonSize;
        atmData.moonBrightness        = sunMoon->moonBrightness;
        atmData.starBrightness        = sunMoon->starBrightness;
        atmData.moonColor[0]          = sunMoon->moonColor.x;
        atmData.moonColor[1]          = sunMoon->moonColor.y;
        atmData.moonColor[2]          = sunMoon->moonColor.z;
        resources.Update(h.atmosphereCB, &atmData, sizeof(AtmosphereCB));

        renderer::DrawCall dc;
        dc.vertexBuffer       = h.skyVB;
        dc.indexBuffer        = h.skyIB;
        dc.indexCount         = h.skyIndexCount;
        dc.shader             = h.sunMoonShader;
        dc.pipelineState      = h.sunMoonPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        dc.constantBuffers[cb::LIGHT] = h.lightCB;
        dc.constantBuffers[cb::ATMOSPHERE] = h.atmosphereCB;
        SubmitCounted(ctx, out, dc);
        // 後段の大気フォグが同じb6を読むため、ディスクの輝度と空の散乱係数を混同させない。
        resources.Update(h.atmosphereCB, &skyData, sizeof(skyData));
    }
}


std::string_view SkyPass::Name() const
{
    // パスの名前。レンダーグラフとプロファイラーの表示に使われる。
    return "Sky";
}

void SkyPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // 深度が最遠 (Reversed-Z で 0) の画素だけを埋めるので、既に描かれた不透明を読み書きする。
    builder.ReadWrite(resname::HDR);
}

void SkyPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 空の PSO を描画前に作らせる。描画先は HDR バッファー。
    RequestDrawPipeline(sink, ctx.handles.skyShader, ctx.handles.skyPSO, ctx.resourceRegistry.Target(resname::HDR));
}

void SkyPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // パス実行の入口。実処理は ExecuteSkyPass に任せる。
    ExecuteSkyPass(ctx, out);
}

std::string_view SunMoonPass::Name() const
{
    // パスの名前。レンダーグラフとプロファイラーの表示に使われる。
    return "SunMoon";
}

void SunMoonPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // 太陽・月の描画は HDR バッファーを読み書きする。
    builder.ReadWrite(resname::HDR);
}

void SunMoonPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 太陽・月の PSO を、描画前に作らせる。描画先は HDR バッファー。
    RequestDrawPipeline(sink, ctx.handles.sunMoonShader, ctx.handles.sunMoonPSO, ctx.resourceRegistry.Target(resname::HDR));
}

void SunMoonPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // パス実行の入口。実処理は ExecuteSunMoonPass に任せる。
    ExecuteSunMoonPass(ctx, out);
}

} // namespace fbzz::renderer
