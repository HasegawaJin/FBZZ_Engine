/// @file    ViewAdvancedConstants.cpp
/// @brief   ビューごとの AdvancedGraphics 定数 (IBL・反射・ボリューム・画面・露出・ポスト効果) の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace fbzz::renderer {

namespace {

constexpr float MOTION_BLUR_REFERENCE_SECONDS = 1.0f / 60.0f; ///< モーションブラーの強さ (シャッターの開く割合) を定義するフレーム時間 [s]。
constexpr float MOTION_BLUR_MIN_FRAME_SCALE = 0.25f; ///< 15 Hz 未満の長いフレームでぶれを縮めすぎない下限。
constexpr float MOTION_BLUR_MAX_FRAME_SCALE = 4.0f; ///< 240 Hz を超える短いフレームでぶれを伸ばしすぎない上限。

/// @brief 画面の速度 (1 フレームの移動量) に掛け、ぶれの長さを 60 Hz で撮ったときの長さに揃える倍率。
/// @param[in] frameSeconds 前回の描画からの実時間 [s]。0 以下 (停止中・初回) は補正しない。
/// @return 60 Hz 基準のフレーム時間 ÷ 実際のフレーム時間。フレームレートが変わってもぶれの長さが変わらない。
float MotionBlurFrameScale(float frameSeconds)
{
    // フレーム時間に応じてモーションブラーの強さを補正する倍率を返す。フレームが長い (FPS が低い) ほど 1 フレームの移動量が増えるので、倍率を下げて、見た目のぶれの長さをそろえる。
    if (frameSeconds <= 0.0f) {
        return 1.0f;
    }
    return std::clamp(MOTION_BLUR_REFERENCE_SECONDS / frameSeconds, MOTION_BLUR_MIN_FRAME_SCALE, MOTION_BLUR_MAX_FRAME_SCALE);
}

} // namespace

namespace {
/// IBL (環境光を事前に計算したテクスチャ) の設定を書く。使えないのにテクスチャを読むと壊れるので、使えないときは強さを 0 にして、周囲の単色へ戻す。
/// @param[in] iblReady IBL の資源が揃っていて、テクスチャを読んでよいか。
void FillIblConstants(AdvancedGraphicsCB& agData, const RenderSettings& rs, const AdvancedViewInput& input, bool iblReady)
{
    agData.iblIntensity          = iblReady ? rs.ibl.intensity * input.reflectionProbeIntensity : 0.0f;
    agData.iblDiffuseScale       = rs.ibl.diffuseScale;
    agData.iblSpecularScale      = rs.ibl.specularScale;
    // 動的 IBL は SkyLightBake が焼いた prefilter mip 数に合わせる (maxMip = mip 数 - 1)。
    agData.iblMaxMipLevel        = input.dynamicIblReady
        ? input.dynamicIblMipCount - 1
        : rs.ibl.maxMipLevel;
}

/// SSR (画面空間の反射) と体積光の設定を書く。
void FillReflectionAndVolumeConstants(AdvancedGraphicsCB& agData, const RenderSettings& rs)
{
    agData.ssrMaxDistance        = rs.ssr.maxDistance;
    agData.ssrThickness          = rs.ssr.thickness;
    agData.ssrSteps              = rs.ssr.steps;
    agData.ssrIntensity          = rs.ssr.enabled ? rs.ssr.intensity : 0.0f;
    agData.volLightIntensity     = rs.IsVolumetricLightActive() ? rs.volumetricLight.intensity : 0.0f;
    agData.volScattering         = rs.volumetricLight.scattering;
    agData.volSteps              = rs.volumetricLight.steps;
    agData.volMaxDist            = rs.volumetricLight.maxDist;
    agData.volMinDist            = rs.volumetricLight.minDist;
    agData.volDensity            = rs.volumetricLight.density;
    agData.volHeightFalloff      = rs.volumetricLight.heightFalloff;
    agData.volHeightStart        = rs.volumetricLight.heightStart;
    agData.volTintR              = rs.volumetricLight.tint[0];
    agData.volTintG              = rs.volumetricLight.tint[1];
    agData.volTintB              = rs.volumetricLight.tint[2];
    agData.volEdgeFade           = rs.volumetricLight.edgeFade;
}

/// 前方描画のマテリアルが画面空間 AO / 接触影をどれだけ受けるかと、自動露出を書く。
/// 自動露出は key <= 0 が「無効」の印なので、切ってあるときは 0 のまま渡す。
/// 0.18 は反射率 18% のグレーカード = 写真の露出計が基準にしている明るさ。
/// 結果バッファが無いと Composite は t29 を束縛しない。key を立てたままだと 0 を平均輝度として読み、
/// 露出が上限へ張り付いて白飛びするので、同じ条件で無効にする (CompositePass の束縛条件と対)。
void FillScreenAndExposureConstants(AdvancedGraphicsCB& agData, const RenderSettings& rs, const AdvancedViewInput& input,
    const RenderViewResources& viewTargets)
{
    constexpr float kHalfResScale = 0.5f;
    agData.screenAoStrength            = input.screenAoStrength;
    agData.screenContactShadowStrength = input.screenContactShadowStrength;
    agData.screenAoScale               = kHalfResScale;
    agData.screenContactShadowScale    = kHalfResScale;
    agData.autoExposureKey          = (rs.autoExposure.enabled && viewTargets.exposureResult.IsValid()) ? 0.18f : 0.0f;
    agData.autoExposureCompensation = rs.autoExposure.compensation;
    agData.autoExposureMinEV        = rs.autoExposure.minExposureEV;
    agData.autoExposureMaxEV        = (std::max)(rs.autoExposure.maxExposureEV,
                                                 rs.autoExposure.minExposureEV);
}

/// TAA・モーションブラー・GTAO・接触影・レンズフレア・PCSS (影の端をやわらかくする設定)・LUT・天候の設定を書く。
void FillPostEffectConstants(AdvancedGraphicsCB& agData, const RenderViewInputs& passCtx, const RenderViewResources& viewTargets,
    const AdvancedViewInput& input)
{
    const auto& rs = passCtx.settings;
    agData.taaFeedback           = viewTargets.taa.valid ? rs.taa.feedback : 0.0f;
    agData.taaJitterX            = passCtx.taaJitterNdcX;
    agData.taaJitterY            = passCtx.taaJitterNdcY;
    agData.motionBlurStrength    = rs.motionBlur.enabled
        ? rs.motionBlur.strength * MotionBlurFrameScale(passCtx.unscaledDeltaTime) : 0.0f;
    agData.motionBlurSamples     = rs.motionBlur.samples;
    agData.screenWidth           = static_cast<float>(viewTargets.width);
    agData.screenHeight          = static_cast<float>(viewTargets.height);
    agData.gtaoIntensity         = rs.IsGtaoActive()   ? rs.gtao.intensity : 0.0f;
    agData.gtaoRadius            = rs.gtao.radius;
    agData.gtaoSlices            = rs.gtao.slices;
    agData.gtaoStepsPerSlice     = rs.gtao.stepsPerSlice;
    agData.contactShadowStrength = rs.contactShadow.enabled ? rs.contactShadow.strength  : 0.0f;
    agData.contactShadowRayLen   = rs.contactShadow.rayLength;
    agData.contactShadowSteps    = rs.contactShadow.steps;
    agData.contactShadowThick    = rs.contactShadow.thickness;
    agData.lensFlareIntensity    = rs.lensFlare.enabled ? rs.lensFlare.intensity : 0.0f;
    agData.lensFlareGhostCount   = rs.lensFlare.ghostCount;
    agData.lensFlareHaloWidth    = rs.lensFlare.haloWidth;
    agData.lensFlareDistort      = rs.lensFlare.distortion;
    agData.pcssLightRadius       = rs.shadow.pcssLightRadius;
    agData.pcssEnabled           = rs.shadow.pcssEnabled ? 1 : 0;
    agData.lutBlend              = (rs.lutColorGrading.enabled && passCtx.resources.Get(OwnedHandle(passCtx.resources, &PostProcessResources::proceduralColorLut)) != nullptr)
        ? rs.lutColorGrading.blend : 0.0f;
    agData.weatherWetness = input.weatherWetness;
    agData.weatherDarkening = input.weatherDarkening;
    agData.weatherPuddle = input.weatherPuddle;
    // 前フレームの射影行列と近・遠面。TAA とモーションブラーが、深度から前フレームでの位置を求めるのに使う (ビュー別に持つ)。
    agData.prevViewProjection    = viewTargets.prevViewProjection;
    agData.invPrevViewProjection = viewTargets.invPrevViewProjection;
    agData.taaPreviousNearZ = viewTargets.previousNearZ;
    agData.taaPreviousFarZ = viewTargets.previousFarZ;
    agData.taaPreviousOrthographic = viewTargets.previousOrthographic ? 1.0f : 0.0f;
}
} // namespace

void PrepareAdvancedConstants(RenderViewInputs& passCtx, RenderViewResources& viewTargets,
    const AdvancedViewInput& input, const std::function<void(AdvancedGraphicsCB&)>& prepareProbes)
{
    // 拡張グラフィックスの定数 (IBL・SSR・体積光・露出・TAA・モーションブラー・GTAO・接触影・レンズフレア・天候・前フレームの行列など) をまとめて作り、GPU へ書く。
    // 呼ばれる時期: ビューの描画の準備で、毎フレーム。TAA の feedback だけは、実際の履歴が決まる直前に別に更新する。
    // 対応判定は定数バッファの到着前から固定し、ビュー間で共有する Probe の bake 完了と Reference を切り離す。
    // レイトレーシングで使えるライティングかを判定する (雨や水たまりがあると対象外)。
    passCtx.rayPathLightingSupported = input.weatherWetness == 0.0f && input.weatherPuddle == 0.0f;
    passCtx.rayHitLightingSupported = passCtx.rayPathLightingSupported && !input.reflectionProbeSelected;
    const auto& rs = passCtx.settings;
    const auto& camera = passCtx.camera;
    auto& passHandles = passCtx.handles;
    // AdvancedGraphicsCB (b8) を毎フレーム更新。照明定数をここで揃え、TAA feedback だけは実際の provider が確定した実行直前に更新する。
    if (!viewTargets.advancedGraphicsCB.IsValid()) {
        return;
    }
    AdvancedGraphicsCB agData{};
    // 未バインド SRV をサンプルさせず、確実に ambient へフォールバックさせるための判定。
    // 動的 IBL は .dds を持たないので input.dynamicIblReady を別経路として許可する。
    // Unlit は白の ambientColor を使う。キューブを有効にすると PBR の IBL 分岐がその白を置き換える。
    /// @see Assets/Shaders/Pipeline/Deferred/DeferredLighting.hlsl PSMain の IBL 分岐。
    const bool iblResourcesReady = !rs.IsUnlit() &&
        (input.dynamicIblReady || (rs.ibl.enabled && rs.HasValidIblAssets())) &&
        passCtx.iblIrradiance.IsValid() && passCtx.iblPrefilter.IsValid();
    FillIblConstants(agData, rs, input, iblResourcesReady);
    FillReflectionAndVolumeConstants(agData, rs);
    FillScreenAndExposureConstants(agData, rs, input, viewTargets);
    FillPostEffectConstants(agData, passCtx, viewTargets, input);
    // Light Probe Volume: 焼きを進め、焼き上がったボリュームの拡散 GI を IBL キューブに差し替える。
    // 拡散 GI は IBL の拡散項の置き換えなので、IBL が引けないフレームでは効かせない (マテリアルが IBL 分岐に入らない)。
    if (iblResourcesReady && prepareProbes) {
        prepareProbes(agData);
    }
    passCtx.rayHitLightingSupported = passCtx.rayHitLightingSupported
        && agData.probeVolumes[0].intensity <= 0.0f && agData.probeVolumes[1].intensity <= 0.0f;
    // 作った定数を GPU へ書き、後で TAA が使うため控えも保存する。
    passCtx.resources.Update(viewTargets.advancedGraphicsCB, &agData, sizeof(AdvancedGraphicsCB));
    viewTargets.advancedGraphicsSnapshot = agData;
    viewTargets.advancedGraphicsSnapshotValid = true;
    // ここはジッターを載せない。両方に載せるとジッター差分がそのまま「動き」として
    // 現れ、履歴が毎フレームずれて収束しない。履歴はピクセル中心で収束した絵なので、
    // 引く座標もピクセル中心でなければならない。
    // シェーダーが今フレームの深度 (Reversed-Z) と並べて使うので GPU 用の行列で持つ。
    // 次のフレームのために、今フレームの行列を保存する。
    viewTargets.prevViewProjection    = camera.GetGpuViewProjection();
    viewTargets.invPrevViewProjection = math::Matrix4::Inverse(viewTargets.prevViewProjection);
    viewTargets.previousNearZ = camera.m_near;
    viewTargets.previousFarZ = camera.m_far;
    viewTargets.previousOrthographic = IsOrthographicProjection(camera.m_projection);
}

} // namespace fbzz::renderer
