/// @file    CompositePass.cpp
/// @brief   最終画面の合成パス。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/RayTracingBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterOpticsReads.hpp>
#include "../SkyAtmosphereConstants.hpp"
#include "UnderwaterPassHelpers.hpp"
#include "PostProcessGraphPasses.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace fbzz::renderer {

FBZZ_DEFINE_PASS_WITH(CompositePass, FBZZ_GRAPHICS_API);

namespace {

/// @brief 一定水深の矩形水域を特殊化して合成するシェーダー。Execute と PSO の要求が同じパスを引く。
constexpr const char* WATER_RECTANGLE_COMPOSITE_SHADER = "Assets/Shaders/PostProcess/Color/CompositeWaterRectangle.hlsl";

bool MotionBlurResultWritten(const CompositePass::Inputs& in)
{
    // モーションブラーが今フレーム実際に書く構成か。Setup (読むと申告する) と Run (結果を束縛する) が同じ条件を使うよう 1 か所にまとめる。
    // 条件は MotionBlurPass::Run の早期 return と同じにする。シェーダーが読めずパスが走らなかったフレームに結果テクスチャを読むと、未初期化の絵が出る。
    return !in.layout.dedicatedViewActive && in.motionBlur.enabled && in.postProcessResources.motionBlurShader.IsValid();
}

bool ReadsVolumetricResult(const CompositePass::Inputs& in, bool sceneHasOpticalWater, bool sharedWaterOptics)
{
    // 合成が「体積光 (霧の中を通る光の筋)」の結果テクスチャを読むかどうかを判定する。
    // 読むと申告したのに実際は書かれていない、またはその逆、になるとレンダーグラフの順序がずれるため、条件を 1 か所にまとめている。
    // 呼ばれる時期: Setup (レンダーグラフへの申告) のとき。
    // 体積光が無効なら読まない (結果のテクスチャは、有効なときだけ DeclareViewTransients が申告する)。
    if (!IsVolumetricLightActive(in.volumetricLight, in.graph)) {
        return false;
    }
    // 光学的な水 (水の透過・散乱を計算する水域) がある場面では、水域の共有合成が有効なときだけ体積光を読む。
    if (sceneHasOpticalWater) {
        return sharedWaterOptics && HasOpticalWaterMedium(*in.passInputs.renderInputs, true);
    }
    // 水域が無い場面では、カメラが水中にいて光学的な水中表現を使うときだけ読む。
    const auto& underwater = in.passInputs.Environment().underwater;
    return UsesOpticalUnderwater(underwater) && underwater.lightStrength > 0.0f;
}

/// @brief 当該ビューに一定水深矩形があれば、画素ごとの証明で共通積分を特殊化する。
/// @note 一般経路と同じowner判定を双方のshaderで使い、適合しない画素はcomplement passが描く。
/// @see Docs/design/water-gameplay-visuals.md
bool CanUseWaterRectangleComposite(const CompositePass::Inputs& in)
{
    // 水域の中に「矩形で水深が一定」の水があるかを調べ、あれば専用の速いシェーダー (CompositeWaterRectangle) を使えると判断する。
    // 条件に合わない画素は、通常のシェーダーがもう一度描いて補う (Execute の末尾を参照)。
    // 呼ばれる時期: Execute が、使うシェーダーを選ぶとき。
    if (!in.passInputs.renderInputs) {
        return false;
    }
    // 水域 1 つずつ調べる。範囲外を指す記録や、条件に合わない水域は飛ばす。
    for (const auto& receipt : in.view.waterMedium.bodies) {
        if (receipt.waterInputIndex >= in.passInputs.renderInputs->View().water.size()) {
            continue;
        }
        const auto& input = in.passInputs.renderInputs->View().water[receipt.waterInputIndex];
        const auto& medium = input.medium;
        if (!medium.opticalEnabled || !medium.analyticRectangle
            || (input.constants.terrainInfoParams.x > 0.5f && !medium.depthIsUniform)
            || !medium.plumes.empty()) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        // 水域の境界ボックス (AABB) の 8 つの角を、ワールドの高さに変換して、水面からどれだけ離れうるかを求める。
        // 値が有限でなければ (NaN や無限大) 安全のため専用シェーダーは使わない。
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
        // 波などで水面が動く余裕 (マージン) を、高さの変化量に足す。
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

void CompositePass::Setup(PassBuilder& builder, const Inputs& in) const
{
    // レンダーグラフへの申告: 合成が何を読み、何を書くかを伝える。
    // 読むもの: HDR、有効ならブルーム、水域・体積光・外部反射の結果。書くもの: 出力 (m_output)。
    // 基本の入出力と、他のパスが書いた「合図」(ブラックボード) を、書かれたときだけ読む。
    // 後段 (カスタム効果・FXAA) が読む「直前の結果」は、チェーンの先頭として書く。
    builder.Read(resname::HDR).Write(m_output)
           .WriteBlackboard(bbkey::FXAA_INPUT).WriteBlackboard(bbkey::POST_PROCESS_INPUT)
           .ReadBlackboardIfWritten(bbkey::EXTERNAL_REFLECTION_OUTCOME)
           .ReadBlackboardIfWritten(bbkey::UNDERWATER_LIGHT_ACTIVE);
    if (in.postProcess.bloom.enabled) {
        builder.Read(resname::BLOOM);
    }
    // モーションブラーの結果は一時資源。読むと申告しないと、書いたパスの直後にメモリを他へ譲ってしまう。
    if (MotionBlurResultWritten(in)) {
        builder.Read(resname::MOTION_BLUR_RESULT);
    }
    // レイトレーシング経路のビューは、以降の水域・体積光・反射の読み込みを使わない。
    if (in.layout.dedicatedViewActive) {
        return;
    }

    // 光学的な水の有無と、複数の水域で共有する合成 (共有水域合成) が使えるかを判定する。
    // 水域と体積光は、生成されるグラフ資源だけを読み取る。
    const bool sceneHasOpticalWater = !in.layout.dedicatedViewActive && in.passInputs.renderInputs
        && HasOpticalWaterMedium(*in.passInputs.renderInputs);
    const bool sharedWaterOptics = sceneHasOpticalWater && in.water.waterMediumPlanned
        && in.water.waterInterfacePlanned && in.access.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()
        && in.access.resourceRegistry.Target(resname::WATER_INTERFACE).IsValid();
    if (sharedWaterOptics) {
        DeclareWaterMediumRead(builder);
        DeclareWaterInterfaceRead(builder);
    }
    if (ReadsVolumetricResult(in, sceneHasOpticalWater, sharedWaterOptics)) {
        builder.Read(resname::VOLUMETRIC_RESULT);
    }
    if (in.screenSpace.specularProvider == SpecularProvider::RAY_TRACED) {
        builder.Read(resname::EXTERNAL_REFLECTION_RESULT);
    }
    if (in.screenSpace.externalReflectionReconstructionPrepared) {
        builder.Read(resname::EXTERNAL_REFLECTION_RAW);
    }
}

namespace {

/// @brief 水の合成まわりの判定結果と、共有水域合成に使うテクスチャ。
struct CompositeWaterState {
    bool sceneHasOpticalWater = false; ///< 場面に光学的な水域があるか。
    bool sharedWaterOptics = false; ///< 共有水域合成が使えるか (テクスチャが揃って初めて真)。
    bool underwaterLightWritten = false; ///< 水中の体積光が今フレーム書かれたか。
    renderer::ResourceHandle<renderer::TextureTag> mediumAtlasTexture; ///< 水域の情報をまとめたテクスチャ (媒質アトラス)。
    renderer::ResourceHandle<renderer::TextureTag> waterInterfaceTexture; ///< 水面の界面テクスチャ。
};

/// @brief 画面サイズ・露出・ブルーム・フォグ・レンズ系の効果を定数へ詰める。
/// @param[out] postData 値を書き込む定数。
/// @param[in] in 画面サイズ・時間・ユーザー設定の出どころ。
void FillBasicConstants(PostProcCB& postData, const CompositePass::Inputs& in)
{
    // 「有効なら値、無効なら 0 (または効果が無い値)」の形が多いのは、シェーダーが分岐せずに常に同じ計算をして、無効な効果が結果に影響しないようにするため。
    const auto& pp = in.postProcess;
    // 画面の画素数と、1 画素ぶんの UV の大きさ。
    postData.texelSize[0] = 1.0f / static_cast<float>(in.layout.width);
    postData.texelSize[1] = 1.0f / static_cast<float>(in.layout.height);
    postData.screenSize[0] = static_cast<float>(in.layout.width);
    postData.screenSize[1] = static_cast<float>(in.layout.height);
    // 露出 (全体の明るさ) と時間 (フィルムグレインなどの揺らぎ用)。
    postData.exposure = pp.exposure;
    postData.time = in.passInputs.time;
    // ユーザー設定の発光量はボリューム合成の影響を受けない表示設定 (display) から掛ける。
    postData.bloomIntensity =
        (pp.bloom.enabled ? pp.bloom.intensity : 0.0f) * (std::max)(in.display.bloomScale, 0.0f);
    // 距離フォグ (遠くを霞ませる効果) の設定。
    postData.fogDensity = pp.fog.enabled ? pp.fog.density : 0.0f;
    postData.fogFar = pp.fog.farDistance;
    postData.fogColor[0] = pp.fog.color[0];
    postData.fogColor[1] = pp.fog.color[1];
    postData.fogColor[2] = pp.fog.color[2];
    // フォグ色の出どころ (0=Exponential, 1=Atmosphere)。Atmosphere は b3/b6 から大気散乱を計算する。
    postData.fogSource = static_cast<float>(pp.fog.source);
    // レンズ系の効果: 放射状ブラー、衝撃波リング (爆発などで広がる波紋状の歪み)。
    postData.radialBlur = std::clamp(pp.lens.radialBlur, 0.0f, 1.0f);
    // 衝撃波リング。幅 0 は «輪が無い» ではなく 0 除算なので、下限で止める。
    postData.shockRingAmplitude = std::clamp(pp.lens.shockRingAmplitude, 0.0f, 1.0f);
    postData.shockRingRadius    = (std::max)(pp.lens.shockRingRadius, 0.0f);
    postData.shockRingWidth     = (std::max)(pp.lens.shockRingWidth, 0.001f);
    postData.shockRingCenter[0] = pp.lens.shockRingCenter[0];
    postData.shockRingCenter[1] = pp.lens.shockRingCenter[1];
}

/// @brief カラーグレーディング・ビネット・グレイン・色収差・シャープ・被写界深度・トーンマップを定数へ詰める。
/// @param[out] postData 値を書き込む定数。
/// @param[in] in 設定とレイトレーシング経路の判定の出どころ。
void FillGradingConstants(PostProcCB& postData, const CompositePass::Inputs& in)
{
    const auto& pp = in.postProcess;
    // カラーグレーディング (色味の調整): コントラスト・彩度・色相・色温度・色合い。
    postData.contrast = pp.colorGrading.enabled ? pp.colorGrading.contrast : 0.0f;
    postData.saturation = pp.colorGrading.enabled ? pp.colorGrading.saturation : 1.0f;
    postData.hueShift = pp.colorGrading.enabled ? pp.colorGrading.hueShift : 0.0f;
    postData.temperature = pp.colorGrading.enabled ? pp.colorGrading.temperature : 0.0f;
    postData.tint = pp.colorGrading.enabled ? pp.colorGrading.tint : 0.0f;
    // ビネット (画面周辺を暗くする効果)。
    postData.vignetteIntensity = pp.vignette.enabled ? pp.vignette.intensity : 0.0f;
    postData.vignetteSmoothness = pp.vignette.smoothness;
    postData.vignetteRoundness = pp.vignette.roundness;
    postData.vignetteColor[0] = pp.vignette.color[0];
    postData.vignetteColor[1] = pp.vignette.color[1];
    postData.vignetteColor[2] = pp.vignette.color[2];
    // フィルムグレイン (フィルム写真のような粒状ノイズ)。
    postData.filmGrainIntensity = pp.filmGrain.enabled ? pp.filmGrain.intensity : 0.0f;
    postData.filmGrainResponse = pp.filmGrain.response;
    // 色収差 (レンズによる色のにじみ) と、レンズ歪み。
    postData.chromaticAberration = pp.lens.chromaticAberrationEnabled ? pp.lens.chromaticAberration : 0.0f;
    postData.lensDistortion = pp.lens.distortionEnabled ? pp.lens.distortion : 0.0f;
    // シャープ (輪郭を強調) の設定。
    postData.sharpenStrength = pp.sharpen.enabled ? pp.sharpen.strength : 0.0f;
    postData.sharpenRadius = pp.sharpen.radius;
    // 被写界深度 (ピントの合う範囲以外をぼかす効果) の設定。レイトレーシング経路のビューでは使わない。
    postData.dofFocusDistance = pp.depthOfField.focusDistance;
    postData.dofFocusRange = pp.depthOfField.focusRange;
    postData.dofBlurRadius = pp.depthOfField.enabled && !in.layout.dedicatedViewActive ? pp.depthOfField.blurRadius : 0.0f;
    postData.dofAperture = pp.depthOfField.aperture;
    // 0 = 固定距離、1 = 画面中央、2 = 右寄り、3 = 左寄り。測距点の位置はシェーダーが決める。
    postData.dofAutoFocus = static_cast<float>(pp.depthOfField.autoFocus);
    // トーンマッパーの種類。HDR の広い明るさの範囲を、画面で表示できる範囲へ圧縮する方式。
    postData.toneMapper = static_cast<float>(pp.toneMapper);
}

/// @brief スタイライズ・画質補正・画面フェード・ユーザー明るさを定数へ詰める。
/// @param[out] postData 値を書き込む定数。
/// @param[in] pp ポストプロセスの設定。
/// @param[in] display 表示設定 (ユーザー明るさはボリューム合成の影響を受けないここから直に読む)。
void FillStyleConstants(PostProcCB& postData, const PostProcessSettings& pp, const DisplaySettings& display)
{
    // スタイライズ (絵作りの効果): セピア、色反転、ポスタリゼーション (階調を減らす)、ピクセレート (粗いモザイク)。
    postData.sepiaIntensity = pp.stylized.sepiaEnabled ? pp.stylized.sepiaIntensity : 0.0f;
    postData.invertIntensity = pp.stylized.invertEnabled ? pp.stylized.invertIntensity : 0.0f;
    postData.posterizeLevels = pp.stylized.posterizeEnabled ? pp.stylized.posterizeLevels : 0.0f;
    postData.pixelSize = pp.stylized.pixelateEnabled ? pp.stylized.pixelSize : 0.0f;
    // ブルームの閾値の設定と、明瞭度 (中間の質感を強調する)・シャドウ持ち上げ・ハイライト圧縮・カラーフィルターの設定。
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
    // ユーザー設定の明るさ。ボリューム合成の影響を受けない表示設定 (display) から直に読む。
    // 画面フェード (暗転・白転など) の色と量。
    postData.userBrightness     = display.brightness;
    postData.screenFadeAlpha    = pp.screenFadeAlpha;
    postData.screenFadeColor[0] = pp.screenFadeColor[0];
    postData.screenFadeColor[1] = pp.screenFadeColor[1];
    postData.screenFadeColor[2] = pp.screenFadeColor[2];
}

/// @brief 共有水域合成が使えるかを判定し、使えるなら媒質アトラスと界面のテクスチャを取り出す。
/// @param[in] in 水域の計画・ハンドル表・レンダーグラフ資源の出どころ。
/// @return 判定結果。sharedWaterOptics はテクスチャが両方有効なときだけ真。
CompositeWaterState ResolveSharedWaterOptics(const CompositePass::Inputs& in)
{
    auto& resources = in.core.Resources();
    const auto mediumTable = in.view.waterMedium.table;
    CompositeWaterState water;
    water.sceneHasOpticalWater = !in.layout.dedicatedViewActive && in.passInputs.renderInputs
        && HasOpticalWaterMedium(*in.passInputs.renderInputs);
    water.sharedWaterOptics = water.sceneHasOpticalWater && IsWaterMediumActive(in.water, in.access)
        && IsWaterInterfaceActive(in.water, in.access) && mediumTable.IsValid()
        && resources.Get(mediumTable)
        && in.access.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()
        && in.access.resourceRegistry.Target(resname::WATER_INTERFACE).IsValid();
    if (water.sharedWaterOptics) {
        water.mediumAtlasTexture = resources.RenderTargets().GetColorTexture(in.core.Res().Target(resname::WATER_MEDIUM_ATLAS), 0);
        water.waterInterfaceTexture = resources.RenderTargets().GetColorTexture(in.core.Res().Target(resname::WATER_INTERFACE), 0);
        water.sharedWaterOptics = water.mediumAtlasTexture.IsValid() && water.waterInterfaceTexture.IsValid();
    }
    return water;
}

/// @brief 共有合成に使う水中の最大距離とライトのステップ数を、光学的な全水域の最大値で決める。
void AccumulateWaterMediumLimits(PostProcCB& postData, const CompositePass::Inputs& in)
{
    for (const auto& packedBody : in.view.waterMedium.bodies) {
        if (packedBody.waterInputIndex >= in.passInputs.renderInputs->View().water.size()) {
            continue;
        }
        const auto& body = in.passInputs.renderInputs->View().water[packedBody.waterInputIndex];
        if (!body.medium.opticalEnabled) {
            continue;
        }
        postData.underwaterMaxDistance = (std::max)(postData.underwaterMaxDistance,
                                                     body.medium.maxDistance);
        postData.underwaterLightSteps = (std::max)(postData.underwaterLightSteps,
                                                    static_cast<float>(body.medium.lightSteps));
    }
}

/// @brief 水中・水域の表現に関する定数を詰め、水中の体積光が書かれたかを water へ記録する。
/// @param[out] postData 値を書き込む定数。
/// @param[in] in 水中入力・設定・ブラックボードの出どころ。
/// @param[in,out] water 判定結果。underwaterLightWritten を更新する。
void FillWaterConstants(PostProcCB& postData, const CompositePass::Inputs& in, CompositeWaterState& water)
{
    const auto& underwater = in.passInputs.Environment().underwater;
    // 共有水域合成を使わない場面では、水中の設定をそのまま定数へ詰める。
    if (!in.layout.dedicatedViewActive && !water.sceneHasOpticalWater) {
        FillUnderwaterConstants(postData, underwater);
    }
    if (water.sharedWaterOptics) {
        postData.underwaterOpticalMode = 2.0f;
        postData.underwaterStrength = 1.0f;
        // 共有合成は陸上でも実行する。大気フォグを抑えるかは解決済みのカメラ深度で決める。
        postData.underwaterDepth = UsesOpticalUnderwater(underwater) ? underwater.depth : 0.0f;
        postData.underwaterMaxDistance = 0.0f;
        postData.underwaterLightSteps = 16.0f;
        // 共有合成の場合は、すべての光学的な水域の最大距離とライトのステップ数のうち最大のものを採用する。
        AccumulateWaterMediumLimits(postData, in);
    }
    // 共有水域の準備失敗は縮退させるが、従来の解決済み水中入力の当該フレームの光は保持する。
    // 共有水域の準備が失敗した場合も、従来の水中入力による光があれば使い続ける。
    const bool legacyWaterOptics = !in.layout.dedicatedViewActive && !water.sceneHasOpticalWater
        && UsesOpticalUnderwater(underwater);
    water.underwaterLightWritten = IsVolumetricLightActive(in.volumetricLight, in.graph)
        && (water.sharedWaterOptics || legacyWaterOptics) && in.core.Res().Blackboard(bbkey::UNDERWATER_LIGHT_ACTIVE)
        && in.core.Resources().Get(in.core.Res().Texture(resname::VOLUMETRIC_RESULT));
    postData.underwaterLightReady = water.underwaterLightWritten ? 1.0f : 0.0f;
    if (water.sharedWaterOptics && !water.underwaterLightWritten
        && std::any_of(in.water.waterOpticalDryTiles.begin(), in.water.waterOpticalDryTiles.end(),
                       [](uint32_t tiles) { return tiles != 0u; })) {
        // モード 2.25 は単一パス合成用のタイルマスクを選ぶ。モード 3 は分割描画の範囲を維持する。
        postData.underwaterOpticalMode = 2.25f;
        postData.waterOpticalDryTiles = in.water.waterOpticalDryTiles;
    }
}

/// @brief 合成が使う定数バッファ (カメラ・ライト・ポストプロセス・大気・露出・フロクセル霧) を結び付ける。
/// @param[in,out] compositeDC 結び付け先の描画命令。
/// @param[in] in 定数バッファの更新に使う。
/// @param[in] postData フォグの設定を読むための、組み立て済みの定数。
void BindCompositeBuffers(renderer::DrawCall& compositeDC, const CompositePass::Inputs& in, const PostProcCB& postData)
{
    auto& resources = in.core.Resources();
    // common: カメラ・ライトの定数バッファ、view: ビュー専用の資源、fogResources: フロクセル霧の定数バッファ。
    const auto& common = in.common;
    const auto& view = in.view;
    const auto& fogResources = in.froxelFogResources;
    // ラスタのジオメトリパスを通らないビューでも、合成用のカメラと照明を設定する。
    if (in.layout.dedicatedViewActive) {
        const auto frame = MakeCameraFrameCB(in.core.GetCamera(), 0.0f, 0.0f);
        resources.Update(common.frameCB, &frame, sizeof(frame));
        resources.Update(common.lightCB, &in.passInputs.Lighting().lightData, sizeof(in.passInputs.Lighting().lightData));
    }
    // 定数バッファ (カメラ・ライト・ポストプロセス) をシェーダーに結び付ける。
    compositeDC.constantBuffers[cb::CAMERA] = common.frameCB;
    compositeDC.constantBuffers[cb::LIGHT] = common.lightCB;
    compositeDC.constantBuffers[cb::POSTPROC] = in.postProcessResources.postprocCB;

    // シェーダーが大気フォグを評価する設定なら、空の描画有無にかかわらず当該ビューの b6 を用意する。
    // 大気散乱をフォグ色として使う設定のときだけ、大気の定数バッファを更新して結び付ける。
    const bool usesAtmosphericFog = postData.fogDensity > 0.0f && postData.fogSource > 0.5f;
    if (usesAtmosphericFog) {
        const auto& sky = in.passInputs.Environment().sky;
        const auto atmosphere = MakeSkyAtmosphereConstants(sky ? &*sky : nullptr);
        const auto atmosphereCB = in.skyResources.atmCB;
        resources.Update(atmosphereCB, &atmosphere, sizeof(atmosphere));
        compositeDC.constantBuffers[cb::ATMOSPHERE] = atmosphereCB;
    }

    // b8: ssrIntensity, volLightIntensity, lutBlend 等
    compositeDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    // t29: 自動露出が求めた順応済み平均輝度 (1 要素)。有効なときだけ束縛するのは、
    // Composite.hlsl が autoExposureKey <= 0 で読みに行かず、未束縛のまま読むと 0 が
    // 返って露出が発散するため。
    // 自動露出が有効なときだけ、自動露出の結果を結び付ける。
    if (in.autoExposure.enabled && view.exposureResult.IsValid()) {
        compositeDC.psBuffers[PixelBufferIndex(srv::EXPOSURE_RESULT)] = view.exposureResult;
    }
    // b13 + t23: フロクセル霧。無効でも b13 は常に束縛する。有効/無効は CB の
    // froxelGridZ が持ち、FroxelFogPass が切ると 0 を書き戻すため常に最新を渡せば良い。
    // 束縛を止めると DX11 では前フレームの値が残り、切った瞬間に画面が黒く落ちる。
    // フロクセル霧 (視錐台を 3D ブロックに分けて計算した霧) の定数と、積分済みテクスチャを結び付ける。
    if (fogResources.froxelFogCB.IsValid()) {
        // Reference Path は FroxelFogPass を登録しないので、以前の Raster の有効 CB を明示的に無効化する。
        if (in.layout.dedicatedViewActive) {
            const FroxelFogCB disabled{};
            resources.Update(fogResources.froxelFogCB, &disabled, sizeof(disabled));
        }
        compositeDC.constantBuffers[cb::FROXEL_FOG] = fogResources.froxelFogCB;
        if (!in.layout.dedicatedViewActive && view.froxelIntegrated.IsValid()) {
            compositeDC.textures[srv::FROXEL_FOG] = view.froxelIntegrated;
        }
    }
}

/// @brief 合成が読むテクスチャ (HDR・深度・ブルーム・水中・水域・LUT) を結び付ける。
/// @param[in,out] compositeDC 結び付け先の描画命令。
/// @param[in] in 資源の取得に使う。
/// @param[in] water 水域の判定結果とテクスチャ。
void BindCompositeTextures(renderer::DrawCall& compositeDC, const CompositePass::Inputs& in, const CompositeWaterState& water)
{
    auto& resources = in.core.Resources();
    const auto& post = in.postProcessResources;
    const auto& view = in.view;
    // MotionBlur が有効なら CS が生成した blurred HDR を hdrRT の代わりに t5 へ束縛する。
    // MotionBlurPass が motionBlurResult に完全なブラー済み HDR を書くため、Composite
    // はそれを HDR ソースとして読むだけで良く、Composite.hlsl の変更は不要。
    // 条件は MotionBlurPass::Run の早期 return と同じにする (MotionBlurResultWritten)。
    // モーションブラーが今フレーム実際に書いたかを判定する。
    const bool motionBlurWritten = MotionBlurResultWritten(in);
    const auto motionBlurResult = motionBlurWritten ? in.core.Res().Texture(resname::MOTION_BLUR_RESULT)
                                                    : renderer::ResourceHandle<renderer::TextureTag>{};
    // 合成の元になる画像。モーションブラー結果があればそれ、なければ HDR の色。
    compositeDC.textures[srv::POST_COLOR] = motionBlurWritten
        ? motionBlurResult
        : resources.RenderTargets().GetColorTexture(in.core.Res().Target(resname::HDR), 0);
    // 深度 (被写界深度・フォグ・水中表現で距離が要る)。
    compositeDC.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(in.core.Res().Target(resname::HDR));
    // t10 / t19 / t20 は RenderGraph の外にある永続テクスチャなので、書き手のパスが
    // 走らなかったフレームは前の中身が残る。«設定が有効» ではなく «今フレーム書かれた» で
    // 束縛を決める。未束縛の SRV は 0 を返すので、シェーダー側は分岐なしで素通しになる。
    // ブルームのテクスチャは、今フレーム書かれた場合だけ結び付ける。
    const bool bloomWritten = in.postProcess.bloom.enabled
        && post.bloomDownShader.IsValid() && post.bloomUpShader.IsValid();
    compositeDC.textures[srv::BLOOM] = bloomWritten ? in.core.Res().Texture(resname::BLOOM) : renderer::ResourceHandle<renderer::TextureTag>{};
    // 空気の体積光はHDRへ加算済み。水中の散乱だけ透過後の背景へ一度合成する。
    // 水中の体積光の結果があれば結び付ける。
    if (water.underwaterLightWritten) {
        compositeDC.textures[srv::UNDERWATER_VOLUME] = in.core.Res().Texture(resname::VOLUMETRIC_RESULT);
    }
    if (water.sharedWaterOptics) {
        compositeDC.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = view.waterMedium.table;
        compositeDC.textures[srv::WATER_INTERFACE] = water.waterInterfaceTexture;
        compositeDC.textures[srv::WATER_MEDIUM_ATLAS] = water.mediumAtlasTexture;
    }
    // Procedural LUT (t22) — Renderer互換の32^3 Texture3DをRenderSystemがCPU生成する。
    // 色を一括で変換する LUT (色の対応表。入力の色から出力の色を引く 3D テクスチャ) が有効なら結び付ける。
    if (in.lutColorGrading.enabled && post.proceduralColorLut.IsValid()) {
        compositeDC.textures[srv::LUT_COLOR_GRADE] = post.proceduralColorLut;
    }
}

/// @brief 全画素を 1 回で合成できるシェーダーを選ぶ。水域を重ねないビューでは、その計算を省いた版でも同じ色になる。
/// @param[in] post シェーダーのハンドルの持ち主。
/// @param[in] water 水域の判定結果。
renderer::ResourceHandle<renderer::ShaderTag> SelectCompositeShader(const PostProcessResources& post, const CompositeWaterState& water)
{
    return water.sharedWaterOptics && post.compositeWaterShader.IsValid() ? post.compositeWaterShader : post.compositeShader;
}

/// @brief 合成の描画命令 (全画面三角形 1 枚) を組み立てる。専用シェーダーが使えるなら差し替える。
/// @param[in] in 資源・ハンドル表の出どころ。
/// @param[in] water 水域の判定結果。
/// @param[in] postData 組み立て済みの定数。
renderer::DrawCall BuildCompositeDrawCall(const CompositePass::Inputs& in, const CompositeWaterState& water, const PostProcCB& postData)
{
    // 合成の描画命令の設定を始める。全画面三角形 (頂点 3 つ) を描き、ピクセルシェーダーが全部の調整を行う。
    renderer::DrawCall compositeDC;
    compositeDC.shader = SelectCompositeShader(in.postProcessResources, water);
    if (water.sharedWaterOptics && CanUseWaterRectangleComposite(in)) {
        const auto specialized = in.core.Resources().Shaders().Load(WATER_RECTANGLE_COMPOSITE_SHADER);
        if (specialized.IsValid()) {
            compositeDC.shader = specialized;
        }
    }
    compositeDC.pipelineState = in.common.postprocPSO;
    compositeDC.vertexCount = 3;
    BindCompositeBuffers(compositeDC, in, postData);
    BindCompositeTextures(compositeDC, in, water);
    return compositeDC;
}

} // namespace

void CompositePass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。出力先を取り出して合成を実行する。
    // 最終合成パスの本体。ここまでに作った HDR 画像を、人が画面で見る色へ仕上げて出力へ書く。
    // 画面にどう効くか: トーンマップ (明るさの範囲を画面向けに圧縮)、ブルームの加算、フォグ、色調整、ビネット (周辺減光)、
    // 被写界深度、フィルムグレイン、色収差、水中表現など、画面全体にかかる見た目の調整がまとめて掛かる。
    // 読むもの: HDR (またはモーションブラー結果)、深度、ブルーム、自動露出の結果、フロクセル霧、LUT、水域関連のテクスチャ。
    // 書くもの: 出力 (m_output。LDR 後処理があれば LDR、無ければチェーンの終端)。
    // 呼ばれる時期: ポストプロセスの各効果が出揃ったあと。全画面三角形 1 枚を描き、ピクセルシェーダーで全部の調整を一度に行う。
    auto& gpu = in.core.Resources();
    const auto& post = in.postProcessResources;
    const auto output = resources.Target(m_output);

    // 描画先を切り替える。以降の描画は output に書かれる。
    in.core.Commands().SetRenderTarget(output, gpu);

    // シェーダーへ渡す定数 (PostProcCB) を組み立てる。
    PostProcCB postData{};
    const auto reflectionOutcome = resources.Blackboard(bbkey::EXTERNAL_REFLECTION_OUTCOME);
    const bool rayReflectionDispatched = in.screenSpace.specularProvider == SpecularProvider::RAY_TRACED
        && reflectionOutcome != ExternalReflectionOutcome::NOT_RECORDED;
    const bool rayReflectionActive = rayReflectionDispatched
        && gpu.Get(resources.Texture(ExternalReflectionTexture(reflectionOutcome)));
    // レイトレーシングによる反射と、外部の反射解決が今フレーム使えるかのフラグ。
    postData.rayReflectionEnabled = rayReflectionActive ? 1.0f : 0.0f;
    postData.reflectionResolveEnabled = in.screenSpace.externalReflectionResolvePlanned ? 1.0f : 0.0f;
    FillBasicConstants(postData, in);
    FillGradingConstants(postData, in);
    FillStyleConstants(postData, in.postProcess, in.display);
    // ここから水中・水域の表現の準備。光学的な水があるか、共有の水域合成を使えるかを判定する。
    CompositeWaterState water = ResolveSharedWaterOptics(in);
    FillWaterConstants(postData, in, water);
    // 組み立てた定数を定数バッファに書き込む (CPU から GPU へ値を渡す)。
    gpu.Update(post.postprocCB, &postData, sizeof(PostProcCB));

    renderer::DrawCall compositeDC = BuildCompositeDrawCall(in, water, postData);
    // 合成を GPU に送る。
    in.core.Commands().Submit(compositeDC, gpu);
    // 専用シェーダーを使った場合は、専用シェーダーが担当しなかった画素を通常のシェーダーで描き足す (2 回描く)。
    const auto generalShader = SelectCompositeShader(post, water);
    if (compositeDC.shader != generalShader) {
        // モード 3 は高速シェーダーが書いた画素だけを除外する。更新と描画のコマンド順を保ち、元の HDR 入力を両方で使う。
        postData.underwaterOpticalMode = 3.0f;
        gpu.Update(post.postprocCB, &postData, sizeof(postData));
        compositeDC.shader = generalShader;
        in.core.Commands().Submit(compositeDC, gpu);
    }

    // 後段へ渡すのは今回の出力。終端へ直書きする構成では LDR を申告も更新もしない。
    // 後段 (FXAA など) が読む入力として、今回の出力を登録する。
    const auto latest = gpu.RenderTargets().GetColorTexture(output, 0);
    resources.Blackboard(bbkey::POST_PROCESS_INPUT) = latest;
    resources.Blackboard(bbkey::FXAA_INPUT) = latest;
}

}
