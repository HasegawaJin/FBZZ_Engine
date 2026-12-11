/// @file    VolumetricLightPass.cpp
/// @brief   体積光（ゴッドレイ・光柱）Compute パス。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note レイマーチで各ピクセルのカメラ→シーンのパスをシャドウマップで遮蔽判定しつつ Mie 散乱で積分し、
/// @note HDR バッファへ加算合成する。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/PostProcess/VolumetricCloudResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "UnderwaterPassHelpers.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <algorithm>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>

namespace fbzz::renderer {

FBZZ_DEFINE_PASS_WITH(VolumetricLightPass, FBZZ_GRAPHICS_API);

namespace {

/// @brief 体積光が ResourceManager ごとに 1 つ持つ GPU 資源。
/// @note 寿命は ResourceManager::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Execute と PSO の要求は作られた資源を使うだけで、リセット世代は見ない。
struct VolumetricLightResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> upsampleShader; ///< 低解像度の積分結果を実寸へ拡大する Compute シェーダー。
    ResourceHandle<ShaderTag> copyShader; ///< 積分結果を HDR へ書き足す全画面コピーのシェーダー。
    ResourceHandle<PipelineStateTag> additivePSO; ///< 加算合成・深度なしの PSO 記述。

    void CreateResources(ResourceManager& resources) override
    {
        // 体積光専用のシェーダー (拡大用 Compute と、HDR へ足すためのコピー) と、加算ブレンド・深度なしの PSO (描画設定のまとまり) を作る。
        upsampleShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Lighting/VolumetricLightUpsample.cs.hlsl");
        copyShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
        additivePSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID, renderer::BlendMode::ADDITIVE, renderer::DepthMode::DEPTH_OFF});
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        // 作った PSO を解放し、シェーダーのハンドルを捨てる。
        resources.Release(additivePSO);
        // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
        upsampleShader = {};
        copyShader = {};
        additivePSO = {};
    }
};

/// 体積光の種類の判定結果。
struct LightKinds {
    bool sharedPlanned; ///< 共有の水域の媒質 (光学的に有効なもの) が計画されているか。
    bool air;           ///< 空気中の光 (シャドウマップが使えるとき)。
    bool water;         ///< 水中の光 (水域の媒質が有効なとき)。
};

/// @brief 光の種類を判定する。
LightKinds ResolveLightKinds(const VolumetricLightPass::Inputs& in)
{
    const bool sharedPlanned = in.passInputs.renderInputs && HasOpticalWaterMedium(*in.passInputs.renderInputs);
    const bool submerged = UsesOpticalUnderwater(in.passInputs.Environment().underwater);
    const bool airLight = !submerged && in.shadow.enabled && in.graph.IsPassEnabled("Shadow")
        && in.core.Res().Target(resname::SHADOW_MAP).IsValid();
    const bool waterLight = IsWaterMediumActive(in.water, in.access) && IsWaterInterfaceActive(in.water, in.access)
        && (sharedPlanned ? HasOpticalWaterMedium(*in.passInputs.renderInputs, true)
                          : submerged && in.passInputs.Environment().underwater.lightStrength > 0.0f);
    return {sharedPlanned, airLight, waterLight};
}

/// @brief レイマーチの Compute へ、ライト・影・水域・深度・雲の入力を結び付ける。
void BindVolumetricInputs(const VolumetricLightPass::Inputs& in, renderer::ComputeCall& volDC, bool cloudActive)
{
    auto& resources = in.core.Resources();
    const auto& cluster = in.clusterLightResources;
    const auto& shadow = in.shadowResources;
    // 現在のビューで作り済みのライト一覧とクラスタ (画面を小さな領域に分けたライトの管理) の Z 値を再利用する。水の体積光のために、シーンのライトをもう一度走査することはしない。
    if (in.passInputs.Lighting().clusterLightMode != ClusterLightMode::Legacy) {
        volDC.constantBuffers[cb::CLUSTER] = cluster.clusterCB;
        volDC.srvBuffers[srv::PUNCTUAL_LIGHTS] = in.view.punctualLightBuffer;
        if (UsesClusterLightIndices(in.passInputs.Lighting().clusterLightMode)) {
            volDC.srvBuffers[srv::CLUSTER_INDICES] = cluster.clusterIndexBuffer;
        }
    }
    // 点光源・スポットライトの影とライトクッキー (光の形を決めるテクスチャ) があれば結び付ける。
    if (shadow.punctualShadowCB.IsValid()) {
        volDC.constantBuffers[cb::PUNCTUAL_SHADOW] = shadow.punctualShadowCB;
        volDC.srvInputs[srv::PUNCTUAL_SHADOW] = resources.RenderTargets().GetDepthTexture(in.core.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        volDC.srvInputs[srv::LIGHT_COOKIE] = resources.RenderTargets().GetColorTexture(in.core.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
    // 水域の媒質 (水の濃さなどの表) と、水面の情報があれば結び付ける。水中の光の計算に使う。
    if (IsWaterMediumActive(in.water, in.access) && IsWaterInterfaceActive(in.water, in.access)) {
        volDC.srvBuffers[srv::WATER_MEDIUM_TABLE] = in.view.waterMedium.table;
        volDC.srvInputs[srv::WATER_MEDIUM_ATLAS] = resources.RenderTargets().GetColorTexture(in.core.Res().Target(resname::WATER_MEDIUM_ATLAS), 0);
        volDC.srvInputs[srv::WATER_INTERFACE] = resources.RenderTargets().GetColorTexture(in.core.Res().Target(resname::WATER_INTERFACE), 0);
    }
    // t7: シーン深度。レイ終端に Terrain を含む完全な不透明深度が要る。Terrain は Deferred でも
    // hdrRT の depth へ描かれ GBuffer depth には無いため、GBuffer を読むとゴッドレイが地形を
    // 貫通して手前に漏れる (雲と同じ不具合)。常に hdrRT を読む。
    volDC.srvInputs[srv::DEPTH]       = resources.RenderTargets().GetDepthTexture(in.core.Res().Target(resname::HDR));
    // t8: Shadow map
    volDC.srvInputs[srv::SHADOW]       = resources.RenderTargets().GetDepthTexture(in.core.Res().Target(resname::SHADOW_MAP));
    // 雲が有効なら、雲の形のテクスチャも結び付ける。雲の隙間から差す光の形を作るため。
    if (cloudActive)
        // t26: TEX_CLOUD_SHAPE
        volDC.srvInputs[srv::CLOUD_SHAPE]  = in.cloudResources.cloudShapeTex;
}

/// @brief 2 つの Compute (レイマーチと拡大) を GPU へ送る。bindless (テクスチャを番号で参照する仕組み) が使えないバックエンドでは普通に 2 回送る。
/// 使えるバックエンドでは、1 回のスレッド間の引き渡しの中でまとめて記録し、記録できたかを返す。
bool DispatchVolumetricLight(const VolumetricLightPass::Inputs& in, const renderer::ComputeCall& volDC,
    const renderer::ComputeCall& upsampleDC, const PostProcCB& data)
{
    auto& r = in.core.Commands();
    auto& resources = in.core.Resources();
    // 今回の設定値 (空気用か水用か) を定数バッファへ書く。
    resources.Update(in.postProcessResources.postprocCB, &data, sizeof(data));
    if (!in.core.Info().GetCapabilities().bindless) {
        r.Dispatch(volDC, resources);
        r.Dispatch(upsampleDC, resources);
        return true;
    }
    // 両段の実記録を一回の引渡しで確認する。下段失敗でも初段はrollbackせず、合成へ公開しない。
    /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/threaded-rendering-in-unreal-engine Inter-thread communication.
    bool dispatchesRecorded = false;
    // 2 つの Compute は、スレッド化されたバックエンドでは 1 回の同期した引き渡しを共有する。
    in.core.ResourceOps().ExecuteResourceOperation([&] {
        dispatchesRecorded = r.TryDispatch(volDC, resources)
            && r.TryDispatch(upsampleDC, resources);
    });
    return dispatchesRecorded;
}

/// @brief 水中の光用の設定を作る。水中のパラメーターを詰め、共有水域がある場合は全水域の最大距離とステップ数のうち最大のものを採用し、ポストプロセスの品質設定で制限する。
void FillWaterLightData(const VolumetricLightPass::Inputs& in, bool sharedPlanned, PostProcCB& waterData)
{
    const auto& vol = in.volumetricLight;
    // 水中の光用の設定を作る。水中のパラメーターを詰め、共有水域がある場合は全水域の最大距離とステップ数のうち最大のものを採用する。
    FillUnderwaterConstants(waterData, in.passInputs.Environment().underwater);
    if (sharedPlanned) {
        waterData.underwaterOpticalMode = 1.0f;
        waterData.underwaterLightStrength = 1.0f;
        waterData.underwaterMaxDistance = 0.0f;
        waterData.underwaterLightSteps = 16.0f;
        for (const auto& visibleBody : in.view.waterMedium.bodies) {
            if (visibleBody.waterInputIndex >= in.passInputs.renderInputs->View().water.size()) {
                continue;
            }
            const auto& body = in.passInputs.renderInputs->View().water[visibleBody.waterInputIndex];
            if (!body.medium.opticalEnabled) {
                continue;
            }
            waterData.underwaterMaxDistance = (std::max)(waterData.underwaterMaxDistance, body.medium.maxDistance);
            waterData.underwaterLightSteps = (std::max)(waterData.underwaterLightSteps, static_cast<float>(body.medium.lightSteps));
        }
    }
    // 材質の光学距離・ステップは媒体側の上限。PostProcess の品質予算と強度を迂回しない。
    // 水の媒質が決める距離とステップ数の上限を、ポストプロセスの品質設定 (vol.maxDist、vol.steps) で制限する。ステップは 16〜64 に収める。
    waterData.underwaterMaxDistance = (std::min)(waterData.underwaterMaxDistance, vol.maxDist);
    waterData.underwaterLightSteps = (std::min)(waterData.underwaterLightSteps,
        static_cast<float>(std::clamp(vol.steps, 16, 64)));
    waterData.underwaterLightStrength *= vol.intensity;
    waterData.time = in.passInputs.time;
}

/// @brief 必須の定数バッファと入出力 (raw・結果・深度) が揃っているか。
bool VolumetricInputsReady(const VolumetricLightPass::Inputs& in, const renderer::ComputeCall& volDC, const auto& raw)
{
    auto& resources = in.core.Resources();
    for (const auto slot : {cb::CAMERA, cb::LIGHT, cb::SHADOW, cb::POSTPROC, cb::ADVANCED_GRAPHICS}) {
        if (!resources.Get(volDC.constantBuffers[slot])) {
            return false;
        }
    }
    return resources.Get(raw) && resources.Get(in.core.Res().Texture(resname::VOLUMETRIC_RESULT))
        && resources.Get(volDC.srvInputs[srv::DEPTH]);
}

/// 空気の光を HDR へ足す全画面コピーのシェーダーと PSO。
struct AirLightApply {
    ResourceHandle<ShaderTag> copyShader;       ///< 全画面コピーのシェーダー。
    ResourceHandle<PipelineStateTag> additivePSO; ///< 加算合成・深度なしの PSO。
};

/// @brief 空気中の光: raw を作って拡大し、HDR へ加算する。
void ApplyAirLight(const VolumetricLightPass::Inputs& in, const AirLightApply& targets, bool sharedPlanned,
    const renderer::ComputeCall& volDC, const renderer::ComputeCall& upsampleDC)
{
    auto& r = in.core.Commands();
    auto& resources = in.core.Resources();
    PostProcCB airData{};
    // 時間をシェーダーへ渡す (サンプル位置の揺らぎなどに使う)。
    airData.time = in.passInputs.time;
    // 負のモード値は、空気用の計算で「最初の水面までの距離で打ち切る」ことを有効にする (水面の下に空気の光を描かないため)。
    if (sharedPlanned && resources.Get(volDC.srvInputs[srv::WATER_INTERFACE])) {
        airData.underwaterOpticalMode = -1.0f;
    }
    if (DispatchVolumetricLight(in, volDC, upsampleDC, airData)) {
        // 積分結果を HDR へ加算する。Composite でなくここで足す理由: レイは不透明深度で止まっており、
        // Composite (半透明描画後) まで待つと «水底までの光芒» が水面の手前に描かれる。ここで足せば
        // 後続の透明描画が普通に上へ乗り遮蔽が正しくなる。
        // CS 出力は既に volLightIntensity を掛けてある。ここで再度掛けないこと。
        // Dispatch は OM の RTV/DSV を外すので、描く前に張り直す。
        r.SetRenderTarget(in.core.Res().Target(resname::HDR), resources);

        // 拡大した結果を、色をそのまま読む全画面三角形で HDR に加算する。
        renderer::DrawCall applyDC;
        applyDC.shader        = targets.copyShader;
        applyDC.pipelineState = targets.additivePSO;
        applyDC.vertexCount   = 3;
        // TEX_GBUFFER0: CopyColor の入力スロット
        applyDC.textures[srv::POST_COLOR]   = in.core.Res().Texture(resname::VOLUMETRIC_RESULT);
        // 加算の描画を GPU に送る。
        r.Submit(applyDC, resources);
    }
}

} // namespace

void VolumetricLightPass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // 体積光 (ゴッドレイ・光柱。光が空気中のちりに散乱して筋として見える効果) パスの本体。空気中の光と、水中の光の 2 種類を扱う。
    // 画面にどう効くか: 窓や木の隙間から差し込む光の筋が見え、空気の厚みが表現される。水中では水中に差す光の筋になる。
    // 読むもの: 深度、シャドウマップ (光が遮られているか)、カメラ・ライト・影の定数、雲の 3D ノイズ、水域のテクスチャ。
    // 書くもの: 低解像度の積分結果 (VOLUMETRIC_RAW)、拡大した結果 (VOLUMETRIC_RESULT)。空気の光はここで HDR へ加算し、水中の光は Composite が使う。
    // 呼ばれる時期: 不透明物とシャドウマップが出来たあと、Composite より前。
    // 手順: (1) レイマーチで低解像度の raw を作る Compute、(2) 深度を見ながら全解像度へ拡大する Compute、(3) 空気の光を HDR へ足す全画面描画。
    // 水中の光を書いたかの合図を、いったん「書いていない」に戻す。実際に書けたときだけ true にする。
    in.core.Res().Blackboard(bbkey::UNDERWATER_LIGHT_ACTIVE) = false;
    // 別名。resources: GPU 資源の管理、view: ビュー専用の結果テクスチャ、post: ポストプロセスの資源、clouds: 雲の資源、common: 共有の定数バッファ。
    auto& resources   = in.core.Resources();
    const auto& view  = in.view;
    const auto& post  = in.postProcessResources;
    const auto& clouds = in.cloudResources;
    const auto& common = in.common;
    // レイトレーシング経路のビュー、または体積光が無効なときは何もしない。
    if (in.layout.dedicatedViewActive || !IsVolumetricLightActive(in.volumetricLight, in.graph)) {
        return;
    }
    // 光の種類を判定する。airLight: 空気中の光 (シャドウマップが使えるとき)。waterLight: 水中の光 (水域の媒質が有効なとき)。
    const auto raw    = in.core.Res().Texture(resname::VOLUMETRIC_RAW);
    const auto kinds = ResolveLightKinds(in);
    const bool sharedPlanned = kinds.sharedPlanned;
    const bool airLight = kinds.air;
    const bool waterLight = kinds.water;

    // どちらの光も無い、または必要なシェーダーやテクスチャが無いときは何もしない。
    if ((!airLight && !waterLight) || !post.volumetricShader.IsValid() || !in.core.Res().Texture(resname::VOLUMETRIC_RESULT).IsValid()
        || !raw.IsValid() || in.layout.width == 0u || in.layout.height == 0u) {
        return;
    }

    // 体積光専用の資源 (ResourceManager ごとに 1 つ) を取り出す。
    const auto& owned = in.core.Owner<VolumetricLightResources>();
    const auto upsampleShader = owned.upsampleShader;
    const auto copyShader = owned.copyShader;
    const auto additivePSO = owned.additivePSO;
    if (!upsampleShader.IsValid()) {
        return;
    }

    // 雲の切れ間から差す光の線は、シャドウマップに写らない頭上の雲で光芒を遮って作る。雲は画面空間
    // レイマーチで描くためシャドウマップに入らず、同じ密度場 (CloudVolume.hlsli) を引かないと
    // 光芒は一様な靄のままで «雲の隙間» の形が出ない。
    // 雲の定数を更新し、雲が有効かを得る。
    const bool cloudActive = UpdateVolumetricCloudConstants(resources, clouds, in.passInputs);

    // 深度バッファ(t7)とシャドウマップ(t8)をサンプルしてレイマーチ。Henyey-Greenstein 散乱で
    // 積分解像度は実リソースから求める。モード切替と奇数寸法でも全画素を記録する。
    // 1 回目の Compute Shader (レイマーチ) の設定。各画素について、カメラからシーンへ向かう線を少しずつ進み、シャドウマップで光が届くかを確かめて散乱光を足し合わせる。
    renderer::ComputeCall volDC;
    volDC.shader             = post.volumetricShader;
    // b0: CameraConstants
    volDC.constantBuffers[cb::CAMERA] = common.frameCB;
    // b2: VolumetricCloudConstants
    volDC.constantBuffers[cb::VOLUMETRIC_CLOUD] = clouds.volumetricCloudCB;
    // b3: LightConstants (lightDir, lightColor)
    volDC.constantBuffers[cb::LIGHT] = common.lightCB;
    // b4: ShadowConstants (lightVP, bias)
    volDC.constantBuffers[cb::SHADOW] = in.shadowResources.shadowCB;
    volDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    // b8: volSteps, volScattering, volMaxDist
    volDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    BindVolumetricInputs(in, volDC, cloudActive);
    // u4: UAV_VOLUMETRIC
    volDC.uavOutputs[uav::VOLUMETRIC]      = raw;
    // 結果 (raw) の実際の大きさから、必要なグループ数を求める。
    const auto* rawTexture = resources.Get(raw);
    if (!rawTexture) {
        return;
    }
    // 8x8 スレッドのグループで覆う数。(n + 7) / 8 は切り上げ割り算。
    volDC.dispatchX          = (rawTexture->GetWidth() + 7u) / 8u;
    volDC.dispatchY          = (rawTexture->GetHeight() + 7u) / 8u;
    volDC.dispatchZ          = 1;
    // 必須の定数バッファと入出力が揃っているか確かめ、1 つでも無ければ何もせず終了する。
    if (!VolumetricInputsReady(in, volDC, raw)) {
        return;
    }
    // HDR の DSV と同じ深度を読むため、再構成は描画先を束縛しない Compute で行う。
    // 深度差の大きい隣接画素を除き、手前の地形へ奥の光芒がにじむのを抑える。
    /// @see https://developer.download.nvidia.com/assets/gameworks/papers/Fast_Flexible_Physically-Based_Volumetric_Light_Scattering.pdf Apply Lighting / Composite Results
    // 2 回目の Compute Shader (拡大) の設定。低解像度の raw を、深度を見ながら全解像度の結果へ拡大する。
    renderer::ComputeCall upsampleDC;
    upsampleDC.shader = upsampleShader;
    upsampleDC.constantBuffers[cb::CAMERA] = common.frameCB;
    upsampleDC.srvInputs[srv::VOLUMETRIC_RAW] = raw;
    upsampleDC.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(in.core.Res().Target(resname::HDR));
    upsampleDC.uavOutputs[uav::VOLUMETRIC] = in.core.Res().Texture(resname::VOLUMETRIC_RESULT);
    upsampleDC.dispatchX = (in.layout.width + 7u) / 8u;
    upsampleDC.dispatchY = (in.layout.height + 7u) / 8u;
    upsampleDC.dispatchZ = 1;
    // 空気中の光: raw を作って拡大し、HDR へ加算する。
    if (airLight && copyShader.IsValid() && additivePSO.IsValid() && resources.Get(volDC.srvInputs[srv::SHADOW])) {
        ApplyAirLight(in, {copyShader, additivePSO}, sharedPlanned, volDC, upsampleDC);
    }

    // 水中の光が無い、または水域のテクスチャが無いときはここで終了する。
    if (!waterLight || !resources.Get(volDC.srvBuffers[srv::WATER_MEDIUM_TABLE])
        || !resources.Get(volDC.srvInputs[srv::WATER_MEDIUM_ATLAS]) || !resources.Get(volDC.srvInputs[srv::WATER_INTERFACE])) {
        return;
    }

    PostProcCB waterData{};
    FillWaterLightData(in, sharedPlanned, waterData);
    // 水中の光の結果は、Composite が背景に水の透過 (Beer の法則による減衰) をかけたあとに使う。計算が記録できたかを合図に残す。
    in.core.Res().Blackboard(bbkey::UNDERWATER_LIGHT_ACTIVE) = DispatchVolumetricLight(in, volDC, upsampleDC, waterData);
}


void VolumetricLightPass::Setup(PassBuilder& builder, const Inputs& in) const
{
    // レンダーグラフへの申告: シャドウマップ・各種テクスチャを読み、raw と結果を書き、HDR は読み書きする。
    // 点光源の影・ライトクッキー・水の媒質と界面は、このフレームのグラフが資源を持つ (登録簿に載っている) ときだけ読む。
    const auto& registry = in.access.resourceRegistry;
    builder.Read(resname::SHADOW_MAP).Write(resname::VOLUMETRIC_RAW).Write(resname::VOLUMETRIC_RESULT)
           .WriteBlackboard(bbkey::UNDERWATER_LIGHT_ACTIVE);
    if (registry.Target(resname::PUNCTUAL_SHADOW_MAP).IsValid()) {
        builder.Read(resname::PUNCTUAL_SHADOW_MAP);
    }
    if (registry.Target(resname::LIGHT_COOKIE_ATLAS).IsValid()) {
        builder.Read(resname::LIGHT_COOKIE_ATLAS);
    }
    if (registry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    if (registry.Target(resname::WATER_INTERFACE).IsValid()) {
        builder.Read(resname::WATER_INTERFACE).ReadBlackboardIfWritten(bbkey::WATER_INTERFACE_INVALIDATED);
    }
    builder.ReadWrite(resname::HDR);
}

bool VolumetricLightPass::IsEnabled(const Inputs& in) const
{
    // 体積光を実行するか。レイトレーシング経路や無効設定では実行せず、水中表現の設定や水域の有無に応じて判定する。
    if (in.layout.dedicatedViewActive || !IsVolumetricLightActive(in.volumetricLight, in.graph)) {
        return false;
    }
    const auto& water = in.passInputs.Environment().underwater;
    if (!UsesOpticalUnderwater(water)) {
        return true;
    }
    if (in.passInputs.renderInputs && HasOpticalWaterMedium(*in.passInputs.renderInputs)) {
        return HasOpticalWaterMedium(*in.passInputs.renderInputs, true);
    }
    return water.lightStrength > 0.0f;
}

} // namespace fbzz::renderer
