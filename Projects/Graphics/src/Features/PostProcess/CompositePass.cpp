/// @file    CompositePass.cpp
/// @brief   最終画面の合成パス。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../SkyAtmosphereConstants.hpp"
#include "UnderwaterPassHelpers.hpp"
#include "PostProcessGraphPasses.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace fbzz::renderer {
namespace {

/// @brief 一定水深の矩形水域を特殊化して合成するシェーダー。Execute と PSO の要求が同じパスを引く。
constexpr const char* WATER_RECTANGLE_COMPOSITE_SHADER = "Assets/Shaders/PostProcess/Color/CompositeWaterRectangle.hlsl";

bool ReadsVolumetricResult(const RenderPassContext& context, bool sceneHasOpticalWater, bool sharedWaterOptics)
{
    if (!context.settings.IsVolumetricLightActive() || !context.resourceRegistry.Texture(resname::VOLUMETRIC_RESULT).IsValid()) {
        return false;
    }
    if (sceneHasOpticalWater) {
        return sharedWaterOptics && HasOpticalWaterMedium(*context.renderInputs, true);
    }
    const auto& underwater = context.Environment().underwater;
    return UsesOpticalUnderwater(underwater) && underwater.lightStrength > 0.0f;
}

/// @brief 当該ビューに一定水深矩形があれば、画素ごとの証明で共通積分を特殊化する。
/// @note 一般経路と同じowner判定を双方のshaderで使い、適合しない画素はcomplement passが描く。
/// @see Docs/design/water-gameplay-visuals.md
bool CanUseWaterRectangleComposite(const RenderPassContext& ctx)
{
    if (!ctx.renderInputs) {
        return false;
    }
    for (const auto& receipt : ctx.handles.waterMediumBodies) {
        if (receipt.waterInputIndex >= ctx.renderInputs->View().water.size()) {
            continue;
        }
        const auto& input = ctx.renderInputs->View().water[receipt.waterInputIndex];
        const auto& medium = input.medium;
        if (!medium.opticalEnabled || !medium.analyticRectangle
            || (input.constants.terrainInfoParams.x > 0.5f && !medium.depthIsUniform)
            || !medium.plumes.empty()) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        float minimum = (std::numeric_limits<float>::max)();
        float maximum = (std::numeric_limits<float>::lowest)();
        for (uint32_t corner = 0; corner < 8; ++corner) {
            const float x = (corner & 1u) != 0u ? input.aabbMax.x : input.aabbMin.x;
            const float y = (corner & 2u) != 0u ? input.aabbMax.y : input.aabbMin.y;
            const float z = (corner & 4u) != 0u ? input.aabbMax.z : input.aabbMin.z;
            const float height = world.m[1][0] * x + world.m[1][1] * y + world.m[1][2] * z + world.m[1][3];
            if (!std::isfinite(height)) {
                return false;
            }
            minimum = (std::min)(minimum, height);
            maximum = (std::max)(maximum, height);
        }
        const float verticalMargin = input.margin.vertical * (std::max)(1.0f, std::abs(world.m[1][1]))
            + input.margin.horizontal * (std::abs(world.m[1][0]) + std::abs(world.m[1][2])) + 0.001f;
        const float displacement = (std::max)(std::abs(minimum - medium.surfaceY), std::abs(maximum - medium.surfaceY)) + verticalMargin;
        if (!std::isfinite(displacement)) {
            continue;
        }
        return true;
    }
    return false;
}

} // namespace

void CompositePass::Setup(PassBuilder& builder, const RenderPassContext& context) const
{
    builder.Read(resname::HDR).Write(m_output)
           .ReadBlackboardIfWritten(bbkey::RAY_REFLECTION_DISPATCHED)
           .ReadBlackboardIfWritten(bbkey::UNDERWATER_LIGHT_ACTIVE);
    if (context.settings.postProcess.bloom.enabled) {
        builder.Read(resname::BLOOM);
    }
    if (context.rayPathViewActive) {
        return;
    }

    // 水域と体積光は、生成されるグラフ資源だけを読み取る。
    const bool sceneHasOpticalWater = !context.rayPathViewActive && context.renderInputs
        && HasOpticalWaterMedium(*context.renderInputs);
    const bool sharedWaterOptics = sceneHasOpticalWater && context.waterMediumPlanned
        && context.waterInterfacePlanned && context.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()
        && context.resourceRegistry.Target(resname::WATER_INTERFACE).IsValid();
    if (sharedWaterOptics) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).Read(resname::WATER_INTERFACE)
               .ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED)
               .ReadBlackboardIfWritten(bbkey::WATER_INTERFACE_INVALIDATED);
    }
    if (ReadsVolumetricResult(context, sceneHasOpticalWater, sharedWaterOptics)) {
        builder.Read(resname::VOLUMETRIC_RESULT);
    }
    if (context.rayReflectionPlanned) {
        builder.Read(resname::EXTERNAL_REFLECTION_RESULT);
    }
    if (context.rayReflectionReconstructionPrepared) {
        builder.Read(resname::EXTERNAL_REFLECTION_RAW);
    }
}

void CompositePass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& context) const
{
    const auto target = context.resourceRegistry.Target(m_output);
    RequestFullscreenPipeline(sink, context, context.handles.compositeShader, target);

    // 水域の矩形合成シェーダー (CompositeWaterRectangle) は、Execute と同じ条件のときだけ使う。
    const bool sceneHasOpticalWater = !context.rayPathViewActive && context.renderInputs
        && HasOpticalWaterMedium(*context.renderInputs);
    const bool sharedWaterOptics = sceneHasOpticalWater && context.waterMediumPlanned
        && context.waterInterfacePlanned && context.handles.waterMediumTable.IsValid()
        && context.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()
        && context.resourceRegistry.Target(resname::WATER_INTERFACE).IsValid();
    if (sharedWaterOptics && CanUseWaterRectangleComposite(context)) {
        RequestFullscreenPipeline(sink, context, context.resources.Shaders().Load(WATER_RECTANGLE_COMPOSITE_SHADER), target);
    }
}

void CompositePass::Execute(PassResources& resources, RenderPassContext& context)
{
    ExecuteCompositePass(context, resources.Target(m_output));
}

void ExecuteCompositePass(RenderPassContext& ctx, renderer::ResourceHandle<renderer::RenderTargetTag> output)
{
    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    const auto& rs = ctx.settings;

    const auto& pp = rs.postProcess;
    // 書き先は呼び出し側 (CompositePass の出力の申告) が決める。LDR 後処理があれば LDR、無ければチェーンの終端。
    r.SetRenderTarget(output, resources);

    PostProcCB postData{};
    const bool rayReflectionActive = ctx.rayReflectionPlanned && ctx.Res().Blackboard(bbkey::RAY_REFLECTION_DISPATCHED)
        && resources.Get(ctx.handles.rayReflectionResult);
    postData.rayReflectionEnabled = rayReflectionActive ? 1.0f : 0.0f;
    postData.reflectionResolveEnabled = ctx.externalReflectionResolvePlanned ? 1.0f : 0.0f;
    postData.texelSize[0] = 1.0f / static_cast<float>(ctx.width);
    postData.texelSize[1] = 1.0f / static_cast<float>(ctx.height);
    postData.screenSize[0] = static_cast<float>(ctx.width);
    postData.screenSize[1] = static_cast<float>(ctx.height);
    postData.exposure = pp.exposure;
    postData.time = ctx.time;
    // ユーザー設定の発光量はボリューム合成の影響を受けない rs から掛ける。
    postData.bloomIntensity =
        (pp.bloom.enabled ? pp.bloom.intensity : 0.0f) * (std::max)(rs.userBloomScale, 0.0f);
    postData.fogDensity = pp.fog.enabled ? pp.fog.density : 0.0f;
    postData.fogFar = pp.fog.farDistance;
    postData.fogColor[0] = pp.fog.color[0];
    postData.fogColor[1] = pp.fog.color[1];
    postData.fogColor[2] = pp.fog.color[2];
    // フォグ色の出どころ (0=Exponential, 1=Atmosphere)。Atmosphere は b3/b6 から大気散乱を計算する。
    postData.fogSource = static_cast<float>(pp.fog.source);
    postData.radialBlur = std::clamp(pp.lens.radialBlur, 0.0f, 1.0f);
    // 衝撃波リング。幅 0 は «輪が無い» ではなく 0 除算なので、下限で止める。
    postData.shockRingAmplitude = std::clamp(pp.lens.shockRingAmplitude, 0.0f, 1.0f);
    postData.shockRingRadius    = (std::max)(pp.lens.shockRingRadius, 0.0f);
    postData.shockRingWidth     = (std::max)(pp.lens.shockRingWidth, 0.001f);
    postData.shockRingCenter[0] = pp.lens.shockRingCenter[0];
    postData.shockRingCenter[1] = pp.lens.shockRingCenter[1];
    postData.contrast = pp.colorGrading.enabled ? pp.colorGrading.contrast : 0.0f;
    postData.saturation = pp.colorGrading.enabled ? pp.colorGrading.saturation : 1.0f;
    postData.hueShift = pp.colorGrading.enabled ? pp.colorGrading.hueShift : 0.0f;
    postData.temperature = pp.colorGrading.enabled ? pp.colorGrading.temperature : 0.0f;
    postData.tint = pp.colorGrading.enabled ? pp.colorGrading.tint : 0.0f;
    postData.vignetteIntensity = pp.vignette.enabled ? pp.vignette.intensity : 0.0f;
    postData.vignetteSmoothness = pp.vignette.smoothness;
    postData.vignetteRoundness = pp.vignette.roundness;
    postData.vignetteColor[0] = pp.vignette.color[0];
    postData.vignetteColor[1] = pp.vignette.color[1];
    postData.vignetteColor[2] = pp.vignette.color[2];
    postData.filmGrainIntensity = pp.filmGrain.enabled ? pp.filmGrain.intensity : 0.0f;
    postData.filmGrainResponse = pp.filmGrain.response;
    postData.chromaticAberration = pp.lens.chromaticAberrationEnabled ? pp.lens.chromaticAberration : 0.0f;
    postData.lensDistortion = pp.lens.distortionEnabled ? pp.lens.distortion : 0.0f;
    postData.sharpenStrength = pp.sharpen.enabled ? pp.sharpen.strength : 0.0f;
    postData.sharpenRadius = pp.sharpen.radius;
    postData.dofFocusDistance = pp.depthOfField.focusDistance;
    postData.dofFocusRange = pp.depthOfField.focusRange;
    postData.dofBlurRadius = pp.depthOfField.enabled && !ctx.rayPathViewActive ? pp.depthOfField.blurRadius : 0.0f;
    postData.dofAperture = pp.depthOfField.aperture;
    postData.dofAutoFocus = pp.depthOfField.autoFocus != 0 ? 1.0f : 0.0f;
    postData.toneMapper = static_cast<float>(pp.toneMapper);
    postData.sepiaIntensity = pp.stylized.sepiaEnabled ? pp.stylized.sepiaIntensity : 0.0f;
    postData.invertIntensity = pp.stylized.invertEnabled ? pp.stylized.invertIntensity : 0.0f;
    postData.posterizeLevels = pp.stylized.posterizeEnabled ? pp.stylized.posterizeLevels : 0.0f;
    postData.pixelSize = pp.stylized.pixelateEnabled ? pp.stylized.pixelSize : 0.0f;
    postData.bloomThreshold = pp.bloom.threshold;
    postData.bloomSoftKnee = pp.bloom.softKnee;
    postData.clarityStrength = pp.imageQuality.clarityEnabled ? pp.imageQuality.clarityStrength : 0.0f;
    postData.clarityRadius = pp.imageQuality.clarityRadius;
    postData.shadowLift = pp.imageQuality.shadowHighlightEnabled ? pp.imageQuality.shadowLift : 0.0f;
    postData.highlightCompression = pp.imageQuality.shadowHighlightEnabled ? pp.imageQuality.highlightCompression : 0.0f;
    postData.colorFilterIntensity = pp.imageQuality.colorFilterEnabled ? pp.imageQuality.colorFilterIntensity : 0.0f;
    postData.colorFilter[0] = pp.imageQuality.colorFilter[0];
    postData.colorFilter[1] = pp.imageQuality.colorFilter[1];
    postData.colorFilter[2] = pp.imageQuality.colorFilter[2];
    // ユーザー設定の明るさ。ボリューム合成の影響を受けない rs から直に読む。
    postData.userBrightness     = rs.userBrightness;
    postData.screenFadeAlpha    = pp.screenFadeAlpha;
    postData.screenFadeColor[0] = pp.screenFadeColor[0];
    postData.screenFadeColor[1] = pp.screenFadeColor[1];
    postData.screenFadeColor[2] = pp.screenFadeColor[2];
    const auto& underwater = ctx.Environment().underwater;
    const bool sceneHasOpticalWater = !ctx.rayPathViewActive && ctx.renderInputs
        && HasOpticalWaterMedium(*ctx.renderInputs);
    renderer::ResourceHandle<renderer::TextureTag> mediumAtlasTexture;
    renderer::ResourceHandle<renderer::TextureTag> waterInterfaceTexture;
    bool sharedWaterOptics = sceneHasOpticalWater && IsWaterMediumActive(ctx)
        && IsWaterInterfaceActive(ctx) && h.waterMediumTable.IsValid()
        && resources.Get(h.waterMediumTable)
        && ctx.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()
        && ctx.resourceRegistry.Target(resname::WATER_INTERFACE).IsValid();
    if (sharedWaterOptics) {
        mediumAtlasTexture = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::WATER_MEDIUM_ATLAS), 0);
        waterInterfaceTexture = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::WATER_INTERFACE), 0);
        sharedWaterOptics = mediumAtlasTexture.IsValid() && waterInterfaceTexture.IsValid();
    }
    if (!ctx.rayPathViewActive && !sceneHasOpticalWater) {
        FillUnderwaterConstants(postData, underwater);
    }
    if (sharedWaterOptics) {
        postData.underwaterOpticalMode = 2.0f;
        postData.underwaterStrength = 1.0f;
        // 共有合成は陸上でも実行する。大気フォグを抑えるかは解決済みのカメラ深度で決める。
        postData.underwaterDepth = UsesOpticalUnderwater(underwater) ? underwater.depth : 0.0f;
        postData.underwaterMaxDistance = 0.0f;
        postData.underwaterLightSteps = 16.0f;
        for (const auto& packedBody : h.waterMediumBodies) {
            if (packedBody.waterInputIndex >= ctx.renderInputs->View().water.size()) {
                continue;
            }
            const auto& body = ctx.renderInputs->View().water[packedBody.waterInputIndex];
            if (!body.medium.opticalEnabled) {
                continue;
            }
            postData.underwaterMaxDistance = (std::max)(postData.underwaterMaxDistance,
                                                         body.medium.maxDistance);
            postData.underwaterLightSteps = (std::max)(postData.underwaterLightSteps,
                                                        static_cast<float>(body.medium.lightSteps));
        }
    }
    // 共有水域の準備失敗は縮退させるが、従来の解決済み水中入力の当該フレームの光は保持する。
    const bool legacyWaterOptics = !ctx.rayPathViewActive && !sceneHasOpticalWater
        && UsesOpticalUnderwater(underwater);
    const bool underwaterLightWritten = rs.IsVolumetricLightActive()
        && (sharedWaterOptics || legacyWaterOptics) && ctx.Res().Blackboard(bbkey::UNDERWATER_LIGHT_ACTIVE)
        && h.volumetricResult.IsValid() && resources.Get(h.volumetricResult);
    postData.underwaterLightReady = underwaterLightWritten ? 1.0f : 0.0f;
    if (sharedWaterOptics && !underwaterLightWritten
        && std::any_of(ctx.waterOpticalDryTiles.begin(), ctx.waterOpticalDryTiles.end(),
                       [](uint32_t tiles) { return tiles != 0u; })) {
        // モード 2.25 は単一パス合成用のタイルマスクを選ぶ。モード 3 は分割描画の範囲を維持する。
        postData.underwaterOpticalMode = 2.25f;
        postData.waterOpticalDryTiles = ctx.waterOpticalDryTiles;
    }
    resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

    renderer::DrawCall compositeDC;
    compositeDC.shader = h.compositeShader;
    if (sharedWaterOptics && CanUseWaterRectangleComposite(ctx)) {
        const auto specialized = resources.Shaders().Load(WATER_RECTANGLE_COMPOSITE_SHADER);
        if (specialized.IsValid()) {
            compositeDC.shader = specialized;
        }
    }
    compositeDC.pipelineState = h.postprocPSO;
    compositeDC.vertexCount = 3;
    // ラスタのジオメトリパスを通らないビューでも、合成用のカメラと照明を設定する。
    if (ctx.rayPathViewActive) {
        const auto frame = MakeCameraFrameCB(ctx.camera, 0.0f, 0.0f);
        resources.Update(h.frameCB, &frame, sizeof(frame));
        resources.Update(h.lightCB, &ctx.Lighting().lightData, sizeof(ctx.Lighting().lightData));
    }
    compositeDC.constantBuffers[cb::CAMERA] = h.frameCB;
    compositeDC.constantBuffers[cb::LIGHT] = h.lightCB;
    compositeDC.constantBuffers[cb::POSTPROC] = h.postprocCB;

    // シェーダーが大気フォグを評価する設定なら、空の描画有無にかかわらず当該ビューの b6 を用意する。
    const bool usesAtmosphericFog = postData.fogDensity > 0.0f && postData.fogSource > 0.5f;
    if (usesAtmosphericFog) {
        const auto& sky = ctx.Environment().sky;
        const auto atmosphere = MakeSkyAtmosphereConstants(sky ? &*sky : nullptr);
        resources.Update(h.atmosphereCB, &atmosphere, sizeof(atmosphere));
        compositeDC.constantBuffers[cb::ATMOSPHERE] = h.atmosphereCB;
    }

    // b8: ssrIntensity, volLightIntensity, lutBlend 等
    compositeDC.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    // t29: 自動露出が求めた順応済み平均輝度 (1 要素)。有効なときだけ束縛するのは、
    // Composite.hlsl が autoExposureKey <= 0 で読みに行かず、未束縛のまま読むと 0 が
    // 返って露出が発散するため。
    if (rs.autoExposure.enabled && h.exposureResult.IsValid()) {
        compositeDC.psBuffers[PixelBufferIndex(srv::EXPOSURE_RESULT)] = h.exposureResult;
    }
    // b13 + t23: フロクセル霧。無効でも b13 は常に束縛する。有効/無効は CB の
    // froxelGridZ が持ち、FroxelFogPass が切ると 0 を書き戻すため常に最新を渡せば良い。
    // 束縛を止めると DX11 では前フレームの値が残り、切った瞬間に画面が黒く落ちる。
    if (h.froxelFogCB.IsValid()) {
        // Reference Path は FroxelFogPass を登録しないので、以前の Raster の有効 CB を明示的に無効化する。
        if (ctx.rayPathViewActive) {
            const FroxelFogCB disabled{};
            resources.Update(h.froxelFogCB, &disabled, sizeof(disabled));
        }
        compositeDC.constantBuffers[cb::FROXEL_FOG] = h.froxelFogCB;
        if (!ctx.rayPathViewActive && h.froxelIntegrated.IsValid()) {
            compositeDC.textures[srv::FROXEL_FOG] = h.froxelIntegrated;
        }
    }
    // MotionBlur が有効なら CS が生成した blurred HDR を hdrRT の代わりに t5 へ束縛する。
    // MotionBlurPass が motionBlurResult に完全なブラー済み HDR を書くため、Composite
    // はそれを HDR ソースとして読むだけで良く、Composite.hlsl の変更は不要。
    // 条件は ExecuteMotionBlurPass の早期 return と同じにする。シェーダーが読めずパスが走らなかった
    // フレームに結果テクスチャを読むと、前のフレーム (または未初期化) の絵が出る。
    const bool motionBlurWritten = !ctx.rayPathViewActive && rs.motionBlur.enabled
        && h.motionBlurShader.IsValid() && h.motionBlurResult.IsValid();
    compositeDC.textures[srv::POST_COLOR] = motionBlurWritten
        ? h.motionBlurResult
        : resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0);
    compositeDC.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    // t10 / t19 / t20 は RenderGraph の外にある永続テクスチャなので、書き手のパスが
    // 走らなかったフレームは前の中身が残る。«設定が有効» ではなく «今フレーム書かれた» で
    // 束縛を決める。未束縛の SRV は 0 を返すので、シェーダー側は分岐なしで素通しになる。
    const bool bloomWritten = pp.bloom.enabled
        && h.bloomDownShader.IsValid() && h.bloomUpShader.IsValid();
    compositeDC.textures[srv::BLOOM] = bloomWritten ? ctx.Res().Texture(resname::BLOOM) : renderer::ResourceHandle<renderer::TextureTag>{};
    // 空気の体積光はHDRへ加算済み。水中の散乱だけ透過後の背景へ一度合成する。
    if (underwaterLightWritten) {
        compositeDC.textures[srv::UNDERWATER_VOLUME] = ctx.Res().Texture(resname::VOLUMETRIC_RESULT);
    }
    if (sharedWaterOptics) {
        compositeDC.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = h.waterMediumTable;
        compositeDC.textures[srv::WATER_INTERFACE] = waterInterfaceTexture;
        compositeDC.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlasTexture;
    }
    // Procedural LUT (t22) — Renderer互換の32^3 Texture3DをRenderSystemがCPU生成する。
    if (rs.lutColorGrading.enabled && h.proceduralColorLut.IsValid()) {
        compositeDC.textures[srv::LUT_COLOR_GRADE] = h.proceduralColorLut;
    }
    r.Submit(compositeDC, resources);
    if (compositeDC.shader != h.compositeShader) {
        // モード 3 は高速シェーダーが書いた画素だけを除外する。更新と描画のコマンド順を保ち、元の HDR 入力を両方で使う。
        postData.underwaterOpticalMode = 3.0f;
        resources.Update(h.postprocCB, &postData, sizeof(postData));
        compositeDC.shader = h.compositeShader;
        r.Submit(compositeDC, resources);
    }

    // 後段へ渡すのは今回の出力。終端へ直書きする構成では LDR を申告も更新もしない。
    h.postProcessInput = resources.RenderTargets().GetColorTexture(output, 0);
    h.fxaaInput = h.postProcessInput;
}

}
