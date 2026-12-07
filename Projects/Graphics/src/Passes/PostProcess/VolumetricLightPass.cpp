/// @file    VolumetricLightPass.cpp
/// @brief   体積光（ゴッドレイ・光柱）Compute パス。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note レイマーチで各ピクセルのカメラ→シーンのパスをシャドウマップで遮蔽判定しつつ Mie 散乱で積分し、
/// @note HDR バッファへ加算合成する。
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/ComputeCall.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include "UnderwaterPassHelpers.hpp"
#include "../Geometry/GeometryPipelineRequests.hpp"
#include <algorithm>

namespace fbzz::renderer {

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
        upsampleShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Lighting/VolumetricLightUpsample.cs.hlsl");
        copyShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
        additivePSO = resources.Pipelines().Create({
            renderer::RasterizerMode::SOLID,
            renderer::BlendMode::ADDITIVE,
            renderer::DepthMode::DEPTH_OFF
        });
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        resources.Release(additivePSO);
        // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
        upsampleShader = {};
        copyShader = {};
        additivePSO = {};
    }
};

} // namespace

void ExecuteVolumetricLightPass(RenderPassContext& ctx)
{
    ctx.Res().Blackboard(bbkey::UNDERWATER_LIGHT_ACTIVE) = false;
    auto& r           = ctx.renderer;
    auto& resources   = ctx.resources;
    auto& h           = ctx.handles;
    const auto& vol   = ctx.settings.volumetricLight;
    if (ctx.rayPathViewActive || !ctx.settings.IsVolumetricLightActive()) {
        return;
    }
    const auto raw    = ctx.Res().Texture(resname::VOLUMETRIC_RAW);
    const bool sharedPlanned = ctx.renderInputs && HasOpticalWaterMedium(*ctx.renderInputs);
    const bool submerged = UsesOpticalUnderwater(ctx.Environment().underwater);
    const bool airLight = !submerged && ctx.settings.shadowEnabled && ctx.settings.IsPassEnabled("Shadow")
        && ctx.Res().Target(resname::SHADOW_MAP).IsValid();
    const bool waterLight = IsWaterMediumActive(ctx) && IsWaterInterfaceActive(ctx)
        && (sharedPlanned ? HasOpticalWaterMedium(*ctx.renderInputs, true)
                          : submerged && ctx.Environment().underwater.lightStrength > 0.0f);

    if ((!airLight && !waterLight) || !h.volumetricShader.IsValid() || !h.volumetricResult.IsValid()
        || !raw.IsValid() || ctx.width == 0u || ctx.height == 0u) {
        return;
    }

    const auto& owned = resources.Lifetime().AcquireOwnedSystem<VolumetricLightResources>();
    const auto upsampleShader = owned.upsampleShader;
    const auto copyShader = owned.copyShader;
    const auto additivePSO = owned.additivePSO;
    if (!upsampleShader.IsValid()) {
        return;
    }

    // 雲の切れ間から差す光の線は、シャドウマップに写らない頭上の雲で光芒を遮って作る。雲は画面空間
    // レイマーチで描くためシャドウマップに入らず、同じ密度場 (CloudVolume.hlsli) を引かないと
    // 光芒は一様な靄のままで «雲の隙間» の形が出ない。
    const bool cloudActive = UpdateVolumetricCloudConstants(ctx);

    // 深度バッファ(t7)とシャドウマップ(t8)をサンプルしてレイマーチ。Henyey-Greenstein 散乱で
    // 積分解像度は実リソースから求める。モード切替と奇数寸法でも全画素を記録する。
    renderer::ComputeCall volDC;
    volDC.shader             = h.volumetricShader;
    // b0: CameraConstants
    volDC.constantBuffers[cb::CAMERA] = h.frameCB;
    // b2: VolumetricCloudConstants
    volDC.constantBuffers[cb::VOLUMETRIC_CLOUD] = h.volumetricCloudCB;
    // b3: LightConstants (lightDir, lightColor)
    volDC.constantBuffers[cb::LIGHT] = h.lightCB;
    // b4: ShadowConstants (lightVP, bias)
    volDC.constantBuffers[cb::SHADOW] = h.shadowCB;
    volDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    // b8: volSteps, volScattering, volMaxDist
    volDC.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    // Reuse the current view's existing light list and per-sample cluster Z; water volume never builds another Scene light scan.
    if (ctx.Lighting().clusterLightMode != ClusterLightMode::Legacy) {
        volDC.constantBuffers[cb::CLUSTER] = h.clusterCB;
        volDC.srvBuffers[srv::PUNCTUAL_LIGHTS] = h.punctualLightBuffer;
        if (UsesClusterLightIndices(ctx.Lighting().clusterLightMode)) {
            volDC.srvBuffers[srv::CLUSTER_INDICES] = h.clusterIndexBuffer;
        }
    }
    if (h.punctualShadowCB.IsValid()) {
        volDC.constantBuffers[cb::PUNCTUAL_SHADOW] = h.punctualShadowCB;
        volDC.srvInputs[srv::PUNCTUAL_SHADOW] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        volDC.srvInputs[srv::LIGHT_COOKIE] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
    if (IsWaterMediumActive(ctx) && IsWaterInterfaceActive(ctx)) {
        volDC.srvBuffers[srv::WATER_MEDIUM_TABLE] = h.waterMediumTable;
        volDC.srvInputs[srv::WATER_MEDIUM_ATLAS] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::WATER_MEDIUM_ATLAS), 0);
        volDC.srvInputs[srv::WATER_INTERFACE] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::WATER_INTERFACE), 0);
    }
    // t7: シーン深度。レイ終端に Terrain を含む完全な不透明深度が要る。Terrain は Deferred でも
    // hdrRT の depth へ描かれ GBuffer depth には無いため、GBuffer を読むとゴッドレイが地形を
    // 貫通して手前に漏れる (雲と同じ不具合)。常に hdrRT を読む。
    volDC.srvInputs[srv::DEPTH]       = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    // t8: Shadow map
    volDC.srvInputs[srv::SHADOW]       = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    if (cloudActive)
        // t26: TEX_CLOUD_SHAPE
        volDC.srvInputs[srv::CLOUD_SHAPE]  = h.cloudShapeTex;
    // u4: UAV_VOLUMETRIC
    volDC.uavOutputs[uav::VOLUMETRIC]      = raw;
    const auto* rawTexture = resources.Get(raw);
    if (!rawTexture) {
        return;
    }
    volDC.dispatchX          = (rawTexture->GetWidth() + 7u) / 8u;
    volDC.dispatchY          = (rawTexture->GetHeight() + 7u) / 8u;
    volDC.dispatchZ          = 1;
    for (const auto slot : {cb::CAMERA, cb::LIGHT, cb::SHADOW, cb::POSTPROC, cb::ADVANCED_GRAPHICS}) {
        if (!resources.Get(volDC.constantBuffers[slot])) {
            return;
        }
    }
    if (!resources.Get(raw) || !resources.Get(h.volumetricResult) || !resources.Get(volDC.srvInputs[srv::DEPTH])) {
        return;
    }
    // HDR の DSV と同じ深度を読むため、再構成は描画先を束縛しない Compute で行う。
    // 深度差の大きい隣接画素を除き、手前の地形へ奥の光芒がにじむのを抑える。
    /// @see https://developer.download.nvidia.com/assets/gameworks/papers/Fast_Flexible_Physically-Based_Volumetric_Light_Scattering.pdf Apply Lighting / Composite Results
    renderer::ComputeCall upsampleDC;
    upsampleDC.shader = upsampleShader;
    upsampleDC.constantBuffers[cb::CAMERA] = h.frameCB;
    upsampleDC.srvInputs[srv::VOLUMETRIC_RAW] = raw;
    upsampleDC.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    upsampleDC.uavOutputs[uav::VOLUMETRIC] = h.volumetricResult;
    upsampleDC.dispatchX = (ctx.width + 7u) / 8u;
    upsampleDC.dispatchY = (ctx.height + 7u) / 8u;
    upsampleDC.dispatchZ = 1;
    const auto dispatchLight = [&](const PostProcCB& data) {
        resources.Update(h.postprocCB, &data, sizeof(data));
        if (!r.GetCapabilities().bindless) {
            r.Dispatch(volDC, resources);
            r.Dispatch(upsampleDC, resources);
            return true;
        }
        // 両段の実記録を一回の引渡しで確認する。下段失敗でも初段はrollbackせず、合成へ公開しない。
        /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/threaded-rendering-in-unreal-engine Inter-thread communication.
        bool dispatchesRecorded = false;
        // Both dispatches share one synchronous render-resource handoff on threaded backends.
        r.ExecuteResourceOperation([&] {
            dispatchesRecorded = r.TryDispatch(volDC, resources)
                && r.TryDispatch(upsampleDC, resources);
        });
        return dispatchesRecorded;
    };

    if (airLight && copyShader.IsValid() && additivePSO.IsValid() && resources.Get(volDC.srvInputs[srv::SHADOW])) {
        PostProcCB airData{};
        airData.time = ctx.time;
        // Negative mode enables the first-water-interface distance cap in the air dispatch.
        if (sharedPlanned && resources.Get(volDC.srvInputs[srv::WATER_INTERFACE])) {
            airData.underwaterOpticalMode = -1.0f;
        }
        if (dispatchLight(airData)) {
            // 積分結果を HDR へ加算する。Composite でなくここで足す理由: レイは不透明深度で止まっており、
            // Composite (半透明描画後) まで待つと «水底までの光芒» が水面の手前に描かれる。ここで足せば
            // 後続の透明描画が普通に上へ乗り遮蔽が正しくなる。
            // CS 出力は既に volLightIntensity を掛けてある。ここで再度掛けないこと。
            // Dispatch は OM の RTV/DSV を外すので、描く前に張り直す。
            r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);

            renderer::DrawCall applyDC;
            applyDC.shader        = copyShader;
            applyDC.pipelineState = additivePSO;
            applyDC.vertexCount   = 3;
            // TEX_GBUFFER0: CopyColor の入力スロット
            applyDC.textures[srv::POST_COLOR]   = h.volumetricResult;
            r.Submit(applyDC, resources);
        }
    }

    if (!waterLight || !resources.Get(volDC.srvBuffers[srv::WATER_MEDIUM_TABLE])
        || !resources.Get(volDC.srvInputs[srv::WATER_MEDIUM_ATLAS]) || !resources.Get(volDC.srvInputs[srv::WATER_INTERFACE])) {
        return;
    }

    PostProcCB waterData{};
    FillUnderwaterConstants(waterData, ctx.Environment().underwater);
    if (sharedPlanned) {
        waterData.underwaterOpticalMode = 1.0f;
        waterData.underwaterLightStrength = 1.0f;
        waterData.underwaterMaxDistance = 0.0f;
        waterData.underwaterLightSteps = 16.0f;
        for (const auto& visibleBody : h.waterMediumBodies) {
            if (visibleBody.waterInputIndex >= ctx.renderInputs->View().water.size()) {
                continue;
            }
            const auto& body = ctx.renderInputs->View().water[visibleBody.waterInputIndex];
            if (!body.medium.opticalEnabled) {
                continue;
            }
            waterData.underwaterMaxDistance = (std::max)(waterData.underwaterMaxDistance, body.medium.maxDistance);
            waterData.underwaterLightSteps = (std::max)(waterData.underwaterLightSteps, static_cast<float>(body.medium.lightSteps));
        }
    }
    // 材質の光学距離・ステップは媒体側の上限。PostProcess の品質予算と強度を迂回しない。
    waterData.underwaterMaxDistance = (std::min)(waterData.underwaterMaxDistance, vol.maxDist);
    waterData.underwaterLightSteps = (std::min)(waterData.underwaterLightSteps,
        static_cast<float>(std::clamp(vol.steps, 16, 64)));
    waterData.underwaterLightStrength *= vol.intensity;
    waterData.time = ctx.time;
    // Composite consumes the water result after applying Beer transmittance to the background.
    ctx.Res().Blackboard(bbkey::UNDERWATER_LIGHT_ACTIVE) = dispatchLight(waterData);
}


void VolumetricLightPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    builder.Read(resname::SHADOW_MAP).Write(resname::VOLUMETRIC_RAW).Write(resname::VOLUMETRIC_RESULT)
           .WriteBlackboard(bbkey::UNDERWATER_LIGHT_ACTIVE);
    if (ctx.resourceRegistry.Target(resname::PUNCTUAL_SHADOW_MAP).IsValid()) {
        builder.Read(resname::PUNCTUAL_SHADOW_MAP);
    }
    if (ctx.resourceRegistry.Target(resname::LIGHT_COOKIE_ATLAS).IsValid()) {
        builder.Read(resname::LIGHT_COOKIE_ATLAS);
    }
    if (ctx.resourceRegistry.Target(resname::WATER_MEDIUM_ATLAS).IsValid()) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    if (ctx.resourceRegistry.Target(resname::WATER_INTERFACE).IsValid()) {
        builder.Read(resname::WATER_INTERFACE).ReadBlackboardIfWritten(bbkey::WATER_INTERFACE_INVALIDATED);
    }
    builder.ReadWrite(resname::HDR);
}

bool VolumetricLightPass::IsEnabled(const RenderPassContext& ctx) const
{
    if (ctx.rayPathViewActive || !ctx.settings.IsVolumetricLightActive()) {
        return false;
    }
    const auto& water = ctx.Environment().underwater;
    if (!UsesOpticalUnderwater(water)) {
        return true;
    }
    if (ctx.renderInputs && HasOpticalWaterMedium(*ctx.renderInputs)) {
        return HasOpticalWaterMedium(*ctx.renderInputs, true);
    }
    return water.lightStrength > 0.0f;
}

void VolumetricLightPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    // 空気の体積光は積分結果を HDR へ加算する全画面コピーで書き足す。
    const auto& owned = ctx.resources.Lifetime().AcquireOwnedSystem<VolumetricLightResources>();
    RequestDrawPipeline(sink, owned.copyShader, owned.additivePSO, ctx.resourceRegistry.Target(resname::HDR));
}

void VolumetricLightPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteVolumetricLightPass(ctx);
}
} // namespace fbzz::renderer
