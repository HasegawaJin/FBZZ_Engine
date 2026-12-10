/// @file    SkyPass.cpp
/// @brief   スカイドーム描画。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyPass.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SunMoonPass.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../../SkyAtmosphereConstants.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>

namespace fbzz::renderer {

void SkyPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // スカイドーム (空を描いた半球) をメインの画面へ描くパス。不透明な物体を描いた後に呼ばれ、物体が描かれていない画素だけに空を描く。
    auto& resources = in.core.Resources();
    const auto& sky = in.skyResources;
    const auto& mesh = sky.skydomeMesh;

    // 空のシェーダーかメッシュが無ければ何もしない。
    if (!sky.skydomeShader.IsValid() || !mesh || !mesh->vertexBuffer.IsValid() || !mesh->indexBuffer.IsValid()) {
        return;
    }

    // 空の設定があるときだけ描く。まず露出・時間のポストプロセス定数と、大気の定数を更新する。
    if (const auto& skySettings = in.passInputs.Environment().sky) {
        PostProcCB skyPostData{};
        skyPostData.exposure = 1.0f;
        skyPostData.time     = in.passInputs.time;
        resources.Update(in.postProcessResources.postprocCB, &skyPostData, sizeof(PostProcCB));

        const auto atmData = MakeSkyAtmosphereConstants(&*skySettings);
        resources.Update(sky.atmCB, &atmData, sizeof(AtmosphereCB));

        // ドームの描画命令。球のメッシュ・空のシェーダー・PSO と、カメラ・ライト・ポストプロセス・大気の定数を指定する。
        renderer::DrawCall dc;
        dc.vertexBuffer       = mesh->vertexBuffer;
        dc.indexBuffer        = mesh->indexBuffer;
        dc.indexCount         = mesh->indexCount;
        dc.shader             = sky.skydomeShader;
        dc.pipelineState      = sky.skydomePSO;
        dc.constantBuffers[cb::CAMERA] = in.common.frameCB;
        dc.constantBuffers[cb::LIGHT] = in.common.lightCB;
        dc.constantBuffers[cb::POSTPROC] = in.postProcessResources.postprocCB;
        dc.constantBuffers[cb::ATMOSPHERE] = sky.atmCB;
        SubmitCounted(in.core, out, dc);
    }
}

void SunMoonPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 太陽・月・星を空へ重ねて描くパス。加算ブレンド (今ある色へ足す) で描く。
    auto& resources = in.core.Resources();
    const auto& sky = in.skyResources;
    const auto& mesh = sky.skydomeMesh;

    if (!sky.sunMoonShader.IsValid() || !mesh || !mesh->vertexBuffer.IsValid() || !mesh->indexBuffer.IsValid()) {
        return;
    }

    const auto& environment = in.passInputs.Environment();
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
        resources.Update(sky.atmCB, &atmData, sizeof(AtmosphereCB));

        renderer::DrawCall dc;
        dc.vertexBuffer       = mesh->vertexBuffer;
        dc.indexBuffer        = mesh->indexBuffer;
        dc.indexCount         = mesh->indexCount;
        dc.shader             = sky.sunMoonShader;
        dc.pipelineState      = sky.sunMoonPSO;
        dc.constantBuffers[cb::CAMERA] = in.common.frameCB;
        dc.constantBuffers[cb::LIGHT] = in.common.lightCB;
        dc.constantBuffers[cb::ATMOSPHERE] = sky.atmCB;
        SubmitCounted(in.core, out, dc);
        // 後段の大気フォグが同じb6を読むため、ディスクの輝度と空の散乱係数を混同させない。
        resources.Update(sky.atmCB, &skyData, sizeof(skyData));
    }
}

void SkyPass::Setup(PassBuilder& builder) const
{
    // 深度が最遠 (Reversed-Z で 0) の画素だけを埋めるので、既に描かれた不透明を読み書きする。
    builder.ReadWrite(resname::HDR);
}

FBZZ_DEFINE_PASS_WITH(SkyPass, FBZZ_GRAPHICS_API);

void SunMoonPass::Setup(PassBuilder& builder) const
{
    // 太陽・月の描画は HDR バッファーを読み書きする。
    builder.ReadWrite(resname::HDR);
}

FBZZ_DEFINE_PASS_WITH(SunMoonPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
