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
#include <Graphics/Features/PostProcess/VolumetricCloudResources.hpp>
#include "../../SkyAtmosphereConstants.hpp"
#include <Graphics/Features/Geometry/Lighting/SkyCapture.hpp>
#include "Graphics/RHI/Commands/DrawCall.hpp"
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <algorithm>
#include <chrono>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

namespace {

// 空のドームや撮影先の資源がそろっているか。まだ作られていなければ描けない。
bool SkyCaptureResourcesReady(const SkyResources& sky)
{
    return sky.HasSkydome() && sky.skyEnvCubeRT.IsValid() && sky.skyCaptureFrameCB.IsValid();
}

// 空の見た目が前回の撮影から変わったか (撮り直す必要があるか) を返す。環境リソースが無いときは、常に撮り直す。
// 大気・照明・雲設定の変更と、間引いた雲時刻・捕捉位置だけを EnvironmentResources が消費する。
// 空の見た目を決める値 (太陽の向き・大気の散乱係数・ライトの色・雲の設定・撮影位置) を署名 (SkySignature) にまとめ、前回との違いを調べてもらう。
bool SkyCaptureNeedsRedraw(const ViewCore& core, EnvironmentResources* environmentResources,
                           const RenderEnvironmentInput& environment, bool captureClouds,
                           const math::Vector3& capturePosition, bool animateCloudSettings)
{
    if (!environmentResources) {
        return true;
    }
    const RenderPassInputs& inputs = core.PassInputs();
    const auto& lightData = inputs.Lighting().lightData;
    const auto* sky = &*environment.sky;
    EnvironmentResources::SkySignature sig;
    sig.sunDirection     = lightData.lightDir.Normalized();
    sig.rayleigh         = sky->rayleighScattering;
    sig.mieScattering    = sky->mieScattering;
    sig.skyScatterIntensity = sky->skyScatterIntensity;
    sig.mieG             = sky->mieG;
    sig.planetRadius     = sky->planetRadius;
    sig.atmosphereRadius = sky->atmosphereRadius;
    sig.lightColor = lightData.lightColor;
    sig.ambientColor = lightData.ambientColor;
    sig.skyDimmer = lightData.skyDimmer;
    sig.shaderVersion = core.Resources().Shaders().Version();
    sig.cloudEnabled = captureClouds;
    sig.cloud = environment.cloud;
    sig.capturePosition = capturePosition;
    // 小さな間隔を float で保てるよう、steady_clock の絶対 epoch ではなく起点からの秒を使う。
    static const auto clockOrigin = std::chrono::steady_clock::now();
    const float captureTime = std::chrono::duration<float>(std::chrono::steady_clock::now() - clockOrigin).count();
    // 変化が無い、または雲の更新を間引いている最中なら、前回のキューブをそのまま使うため撮り直さない。
    return environmentResources->ConsumeDirty(sig, captureTime, inputs.frameStamp, animateCloudSettings);
}

// 撮影で使う定数バッファ (ライト・ポストプロセス・大気、雲が有効なら雲) を更新する。
void UpdateSkyCaptureConstants(const ViewCore& core, const RenderEnvironmentInput& environment, bool captureClouds)
{
    auto& resources = core.Resources();
    const auto& sky = core.Owner<SkyResources>();
    const RenderPassInputs& inputs = core.PassInputs();
    // ライト CB (b3) を更新する。SkyCapture はグラフ実行前に走るため、ForwardPasses が
    // lightCB を更新するより前になる。Skydome は b3 の太陽方向/色/強度を読むため、
    // ここで照明の入力 (lightData) から確定させておく。
    resources.Update(core.Owner<CommonRenderResources>().lightCB, &inputs.Lighting().lightData, sizeof(inputs.Lighting().lightData));

    // 大気 / ポスト CB を SkyPass と同じ値で更新する (b5 / b6)。
    PostProcCB skyPostData{};
    skyPostData.exposure = 1.0f;
    skyPostData.time     = inputs.time;
    resources.Update(core.Owner<PostProcessResources>().postprocCB, &skyPostData, sizeof(PostProcCB));

    // 大気 (空の色を決める散乱の係数など) の定数を作って書き込む。雲が有効なら雲の定数も書く。
    const AtmosphereCB atmosphere = MakeSkyAtmosphereConstants(&*environment.sky);
    resources.Update(sky.atmCB, &atmosphere, sizeof(atmosphere));
    if (captureClouds) {
        resources.Update(core.Owner<VolumetricCloudResources>().volumetricCloudCB, &environment.cloud, sizeof(environment.cloud));
    }
}

// 雲の描画命令を提出する。頂点 3 つの全画面三角形で、雲のシェーダーが各画素の視線方向から雲の濃さを計算する。形状とディテールのノイズ (3D テクスチャ) を読む。
void DrawSkyCaptureClouds(const ViewCore& core)
{
    const auto& sky = core.Owner<SkyResources>();
    const auto& clouds = core.Owner<VolumetricCloudResources>();
    renderer::DrawCall cloudDraw;
    cloudDraw.shader = sky.skyCloudCaptureShader;
    cloudDraw.pipelineState = clouds.volumetricCloudPremultipliedPSO;
    cloudDraw.vertexCount = 3;
    cloudDraw.constantBuffers[cb::CAMERA] = sky.skyCaptureFrameCB;
    cloudDraw.constantBuffers[cb::VOLUMETRIC_CLOUD] = clouds.volumetricCloudCB;
    cloudDraw.constantBuffers[cb::LIGHT] = core.Owner<CommonRenderResources>().lightCB;
    cloudDraw.textures[srv::CLOUD_SHAPE] = clouds.cloudShapeTex;
    cloudDraw.textures[srv::CLOUD_DETAIL] = clouds.cloudDetailTex;
    core.Commands().Submit(cloudDraw, core.Resources());
}

} // namespace

void ExecuteSkyCapturePass(const ViewCore& core, const RenderEnvironmentState& environmentState, bool animateCloudSettings)
{
    // 空を 6 面のキューブマップへ描き込む (撮影する) パス。空連動 IBL の最初の段階で、描いた結果は後段の SkyLightBake が畳み込む。
    // 空や雲が前回の撮影から変わっていなければ、何も描かずに戻って前回のキューブを使い回す。
    // animateCloudSettings は、雲の設定の時間変化に合わせて撮り直してよいかを表す。
    auto& renderer  = core.Commands();
    auto& resources = core.Resources();
    const auto& sky = core.Owner<SkyResources>();
    const auto& clouds = core.Owner<VolumetricCloudResources>();
    // 空連動 IBL の永続状態 (フレームをまたぐ)。撮影結果の公開先。無ければ撮り直しの判定を省き、公開もしない。
    EnvironmentResources* environmentResources = environmentState.environmentResources;

    // 空のドームや撮影先がまだ作られていなければ、描けないので戻る。
    if (!SkyCaptureResourcesReady(sky)) {
        return;
    }
    if (environmentResources && environmentResources->pendingSkyLighting) {
        // 未公開の要求は一件まで。次の空の署名を消費せず、完了後の最新値で撮り直す。
        return;
    }

    const auto& environment = core.PassInputs().Environment();
    if (!environment.sky) {
        return;
    }
    // 捕捉用シェーダーやノイズが欠けたら大気のみへ戻し、未束縛の Texture3D を読まない。
    // 雲も撮影に含めるか。雲が有効で、必要なシェーダー・PSO・定数・ノイズテクスチャがそろっているときだけ true。
    const bool captureClouds = environment.cloudEnabled
        && resources.Get(sky.skyCloudCaptureShader) && resources.Get(clouds.volumetricCloudPremultipliedPSO)
        && resources.Get(clouds.volumetricCloudCB) && resources.Get(clouds.cloudShapeTex) && resources.Get(clouds.cloudDetailTex);
    const math::Vector3 capturePosition = core.GetCamera().m_position;

    // 変化が無い、または雲の更新を間引いている最中なら、前回のキューブをそのまま使うため戻る。
    if (!SkyCaptureNeedsRedraw(core, environmentResources, environment, captureClouds, capturePosition, animateCloudSettings)) {
        // 変化なし / 間引き中 → キャッシュ済みキューブを再利用
        return;
    }

    UpdateSkyCaptureConstants(core, environment, captureClouds);

    // 雲の視線復元も行うため、90°・アスペクト 1 の Reversed-Z 射影と雲の最大距離を使う。
    // 撮影カメラのファー (遠い側の打ち切り距離)。雲を含めるときは雲の最大距離を使う。雲を含めないときは 10 とする。
    const float captureFar = captureClouds ? (std::max)(environment.cloud.cloudNoise.w, 10.0f) : 10.0f;
    constexpr float CAPTURE_NEAR = 0.1f;
    const auto projection = math::Matrix4::PerspectiveReversedZ(
        math::ToRad(CUBEMAP_FACE_FOV_DEGREES), 1.0f, CAPTURE_NEAR, captureFar);

    // 6 面を 1 つずつ描く。各面で、面の向きに合わせたカメラ定数を作り、空のドームを描き、雲があればその上へ全画面三角形で雲を重ねる。
    for (uint32_t face = 0; face < CUBEMAP_FACE_BASES.size(); ++face) {
        // 大気ドームと雲に同じ捕捉面の定数を渡す。雲は実カメラの位置も使う。
        const auto faceFrame = MakeCubemapFaceFrame(capturePosition, face, projection, CAPTURE_NEAR, captureFar);
        DrawSkyCubemapFace(core, sky.skyEnvCubeRT, face, faceFrame);
        if (captureClouds) {
            DrawSkyCaptureClouds(core);
        }
    }

    // キューブ面の RTV を OM から外す。直後の SkyLightBake がこのキューブを SRV (t0) として
    // 読むため、RTV と SRV の同時バインドによる DX11 ハザードを避ける。空ハンドルでバック
    // バッファへ戻し、PS/CS SRV もここで解除される。
    renderer.SetRenderTarget({}, resources);

    // 焼いたキューブを EnvironmentResources へ公開し、後段 SkyLightBake に畳み込みを要求する。
    // 焼いたキューブを環境リソースへ登録し、畳み込み (IBL 用の拡散・鏡面テクスチャの生成) が必要だという印を立てる。
    if (environmentResources) {
        environmentResources->skyEnvCube       = resources.RenderTargets().GetCubemapTexture(sky.skyEnvCubeRT);
        environmentResources->needsConvolution = true;
    }
}

} // namespace fbzz::renderer
