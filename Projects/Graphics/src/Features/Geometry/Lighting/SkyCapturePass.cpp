/// @file    SkyCapturePass.cpp
/// @brief   空連動 IBL (環境システム設計 Phase A) の「①SkyCapture」パス。
/// @author  Hasegawa Jin
/// @date    2026-07-01

/// @note 既存スカイドームシェーダーを 6 面それぞれの view/projection で描き、空を低解像度
/// @note キューブマップ "SkyEnvCube" へ焼く。畳み込み (irradiance/prefilter) は後段の SkyLightBake が行う。

/// @note Skydome.hlsl は色を「オブジェクト空間のレイ方向 (= ドーム頂点)」から計算し、view/projection は
/// @note ドームを画面のどこに置くかにしか使わない。面ごとの view (回転) + 90° 射影を差し替えるだけで
/// @note 各面の大気へ SkyCloudCapture が同じワールド空間の雲を重ねる。
#include "CubemapCapture.hpp"
#include <Graphics/Features/Pipeline/PipelineRequestSubmission.hpp>
#include "../../SkyAtmosphereConstants.hpp"
#include <Graphics/Features/Geometry/Lighting/SkyCapture.hpp>
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <algorithm>
#include <chrono>

namespace fbzz::renderer {

void ExecuteSkyCapturePass(RenderPassContext& ctx, bool animateCloudSettings)
{
    auto& renderer  = ctx.renderer;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    if (!h.skyShader.IsValid() || !h.skyVB.IsValid() || !h.skyIB.IsValid()) {
        return;
    }
    if (!h.skyEnvCubeRT.IsValid() || !h.skyCaptureFrameCB.IsValid()) {
        return;
    }
    if (ctx.environmentResources && ctx.environmentResources->pendingSkyLighting) {
        // 未公開の要求は一件まで。次の空の署名を消費せず、完了後の最新値で撮り直す。
        return;
    }

    const auto& environment = ctx.Environment();
    if (!environment.sky) {
        return;
    }
    const auto* sky = &*environment.sky;
    // 捕捉用シェーダーやノイズが欠けたら大気のみへ戻し、未束縛の Texture3D を読まない。
    const bool captureClouds = environment.cloudEnabled
        && resources.Get(h.skyCloudCaptureShader) && resources.Get(h.volumetricCloudPremultipliedPSO)
        && resources.Get(h.volumetricCloudCB) && resources.Get(h.cloudShapeTex) && resources.Get(h.cloudDetailTex);
    const math::Vector3 capturePosition = ctx.camera.m_position;

    // 大気・照明・雲設定の変更と、間引いた雲時刻・捕捉位置だけを EnvironmentResources が消費する。
    if (ctx.environmentResources) {
        EnvironmentResources::SkySignature sig;
        sig.sunDirection     = ctx.Lighting().lightData.lightDir.Normalized();
        sig.rayleigh         = sky->rayleighScattering;
        sig.mieScattering    = sky->mieScattering;
        sig.skyScatterIntensity = sky->skyScatterIntensity;
        sig.mieG             = sky->mieG;
        sig.planetRadius     = sky->planetRadius;
        sig.atmosphereRadius = sky->atmosphereRadius;
        sig.lightColor = ctx.Lighting().lightData.lightColor;
        sig.ambientColor = ctx.Lighting().lightData.ambientColor;
        sig.skyDimmer = ctx.Lighting().lightData.skyDimmer;
        sig.shaderVersion = resources.Shaders().Version();
        sig.cloudEnabled = captureClouds;
        sig.cloud = environment.cloud;
        sig.capturePosition = capturePosition;
        // 小さな間隔を float で保てるよう、steady_clock の絶対 epoch ではなく起点からの秒を使う。
        static const auto clockOrigin = std::chrono::steady_clock::now();
        const float captureTime = std::chrono::duration<float>(std::chrono::steady_clock::now() - clockOrigin).count();
        if (!ctx.environmentResources->ConsumeDirty(sig, captureTime, ctx.frameStamp, animateCloudSettings))
            // 変化なし / 間引き中 → キャッシュ済みキューブを再利用
            return;
    }

    // ライト CB (b3) を更新する。SkyCapture はグラフ実行前に走るため、ForwardPasses が
    // lightCB を更新するより前になる。Skydome は b3 の太陽方向/色/強度を読むため、
    // ここで ctx.Lighting().lightData から確定させておく。
    resources.Update(h.lightCB, &ctx.Lighting().lightData, sizeof(ctx.Lighting().lightData));

    // 大気 / ポスト CB を SkyPass と同じ値で更新する (b5 / b6)。
    PostProcCB skyPostData{};
    skyPostData.exposure = 1.0f;
    skyPostData.time     = ctx.time;
    resources.Update(h.postprocCB, &skyPostData, sizeof(PostProcCB));

    const AtmosphereCB atmosphere = MakeSkyAtmosphereConstants(sky);
    resources.Update(h.atmosphereCB, &atmosphere, sizeof(atmosphere));
    if (captureClouds) {
        resources.Update(h.volumetricCloudCB, &environment.cloud, sizeof(environment.cloud));
    }

    // 撮影の入口で、6 面の描画が引く PSO (空のドームと、雲を重ねるときの雲) を作らせる。
    PipelineRequestSink requests;
    RequestCaptureSkyPipeline(requests, h, h.skyEnvCubeRT);
    if (captureClouds) {
        PipelineRequest cloudRequest;
        cloudRequest.shader = h.skyCloudCaptureShader;
        cloudRequest.pipelineState = h.volumetricCloudPremultipliedPSO;
        cloudRequest.target = h.skyEnvCubeRT;
        requests.Add(cloudRequest);
    }
    SubmitPipelineRequests(renderer, resources, requests);

    // 雲の視線復元も行うため、90°・アスペクト 1 の Reversed-Z 射影と雲の最大距離を使う。
    const float captureFar = captureClouds ? (std::max)(environment.cloud.cloudNoise.w, 10.0f) : 10.0f;
    constexpr float CAPTURE_NEAR = 0.1f;
    const auto projection = math::Matrix4::PerspectiveReversedZ(
        math::ToRad(CUBEMAP_FACE_FOV_DEGREES), 1.0f, CAPTURE_NEAR, captureFar);

    for (uint32_t face = 0; face < CUBEMAP_FACE_BASES.size(); ++face) {
        // 大気ドームと雲に同じ捕捉面の定数を渡す。雲は実カメラの位置も使う。
        const auto faceFrame = MakeCubemapFaceFrame(capturePosition, face, projection, CAPTURE_NEAR, captureFar);
        DrawSkyCubemapFace(ctx, h.skyEnvCubeRT, face, faceFrame);
        if (captureClouds) {
            renderer::DrawCall cloudDraw;
            cloudDraw.shader = h.skyCloudCaptureShader;
            cloudDraw.pipelineState = h.volumetricCloudPremultipliedPSO;
            cloudDraw.vertexCount = 3;
            cloudDraw.constantBuffers[cb::CAMERA] = h.skyCaptureFrameCB;
            cloudDraw.constantBuffers[cb::VOLUMETRIC_CLOUD] = h.volumetricCloudCB;
            cloudDraw.constantBuffers[cb::LIGHT] = h.lightCB;
            cloudDraw.textures[srv::CLOUD_SHAPE] = h.cloudShapeTex;
            cloudDraw.textures[srv::CLOUD_DETAIL] = h.cloudDetailTex;
            renderer.Submit(cloudDraw, resources);
        }
    }

    // キューブ面の RTV を OM から外す。直後の SkyLightBake がこのキューブを SRV (t0) として
    // 読むため、RTV と SRV の同時バインドによる DX11 ハザードを避ける。空ハンドルでバック
    // バッファへ戻し、PS/CS SRV もここで解除される。
    renderer.SetRenderTarget({}, resources);

    // 焼いたキューブを EnvironmentResources へ公開し、後段 SkyLightBake に畳み込みを要求する。
    if (ctx.environmentResources) {
        ctx.environmentResources->skyEnvCube       = resources.RenderTargets().GetCubemapTexture(h.skyEnvCubeRT);
        ctx.environmentResources->needsConvolution = true;
    }
}

} // namespace fbzz::renderer
