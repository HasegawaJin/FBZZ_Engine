/// @file    RenderResources.cpp
/// @brief   ビュー別の描画資源の準備・リサイズ・解放と、機能ごとの持ち主を引く共通の入口。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/Features/Geometry/Effects/DecalResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/Geometry/VelocityResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Features/PostProcess/VolumetricCloudResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Lighting/LightCookiePass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/DecalConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace fbzz::renderer {
namespace {
/// @note Resize 前のネイティブリソースを ResourceManager から確実に解放する。
void ReleaseRenderViewResources(RenderViewResources& targets, renderer::ResourceManager& resources)
{
    // transient RT も同じ Viewport 寿命に属するため、固定 RT より先に明示解放する。
    targets.pipeline.ReleaseViewResources(resources);
    targets.staticShadowAtlas.Release(resources);
    targets.staticPunctualShadowAtlas.Release(resources);
    targets.staticPunctualShadowReady = 0;
    targets.extensionState.ReleaseAll(resources);
    if (targets.hdr.IsValid()) {
        resources.Release(targets.hdr);
    }
    if (targets.ldr.IsValid()) {
        resources.Release(targets.ldr);
    }
    if (targets.selectionMask.IsValid()) {
        resources.Release(targets.selectionMask);
    }
    if (targets.outline.IsValid()) {
        resources.Release(targets.outline);
    }
    if (targets.objectMask.IsValid()) {
        resources.Release(targets.objectMask);
    }
    if (targets.customPostProcess[0].IsValid()) {
        resources.Release(targets.customPostProcess[0]);
    }
    if (targets.customPostProcess[1].IsValid()) {
        resources.Release(targets.customPostProcess[1]);
    }
    if (targets.upscaleSrc.IsValid()) {
        resources.Release(targets.upscaleSrc);
    }
    if (targets.gbuffer.IsValid()) {
        resources.Release(targets.gbuffer);
    }
    if (targets.velocity.IsValid()) {
        resources.Release(targets.velocity);
    }
    targets.occluderDepth.Release(resources);
    if (targets.decalDepth.IsValid()) {
        resources.Release(targets.decalDepth);
    }
    if (targets.decalMask.IsValid()) {
        resources.Release(targets.decalMask);
    }
    // bloomHalf は bloomChain[0] の別名なので、ここでは解放しない (二重解放になる)。
    for (auto& mip : targets.bloomChain) {
        if (mip.IsValid()) {
            resources.Release(mip);
        }
    }
    for (auto& mip : targets.bloomUpChain) {
        if (mip.IsValid()) {
            resources.Release(mip);
        }
    }
    targets.bloomHalf = {};
    if (targets.bloomFull.IsValid()) {
        resources.Release(targets.bloomFull);
    }
    if (targets.ssaoRaw.IsValid()) {
        resources.Release(targets.ssaoRaw);
    }
    if (targets.ssaoBlur.IsValid()) {
        resources.Release(targets.ssaoBlur);
    }
    if (targets.ssrResult.IsValid()) {
        resources.Release(targets.ssrResult);
    }
    if (targets.volumetricRaw.IsValid()) {
        resources.Release(targets.volumetricRaw);
    }
    if (targets.volumetricResult.IsValid()) {
        resources.Release(targets.volumetricResult);
    }
    if (targets.motionBlurResult.IsValid()) {
        resources.Release(targets.motionBlurResult);
    }
    if (targets.gtaoRaw.IsValid()) {
        resources.Release(targets.gtaoRaw);
    }
    if (targets.gtaoBlur.IsValid()) {
        resources.Release(targets.gtaoBlur);
    }
    if (targets.contactShadowResult.IsValid()) {
        resources.Release(targets.contactShadowResult);
    }
    // どちらも解像度非依存。作り直すと prevVP が Identity へ戻り、
    // MotionBlur / TAA が 1 フレーム乱れるので、保存して復元する。
    auto savedCB         = targets.advancedGraphicsCB;
    const auto savedMaterialCB = targets.gbufferMaterialCB;
    auto savedPrevVP     = targets.prevViewProjection;
    auto savedPrevInvVP  = targets.invPrevViewProjection;
    auto savedTaaIndex   = targets.taaFrameIndex;
    const auto savedNear = targets.previousNearZ, savedFar = targets.previousFarZ;
    const bool savedOrthographic = targets.previousOrthographic;
    // フロクセル霧のボリュームは解像度非依存なので、リサイズで作り直さない。
    // 作り直すと 14MB の確保が走ってフレームが飛ぶうえ、履歴が切れて霧が 1 度暗転する。
    auto savedFroxelA     = targets.froxelScatter;
    auto savedFroxelB     = targets.froxelScatterHistory;
    auto savedFroxelInt   = targets.froxelIntegrated;
    const uint32_t savedFroxelGrid[3] = { targets.froxelGrid[0], targets.froxelGrid[1],
                                          targets.froxelGrid[2] };
    auto savedFroxelState = targets.froxelState;
    // 露出の順応も解像度非依存。リサイズで捨てると画面が一瞬白飛び / 黒潰れする。
    auto savedExposureHistogram = targets.exposureHistogram;
    auto savedExposureResult    = targets.exposureResult;
    const uint32_t savedExposureGeneration = targets.exposureResetGeneration;
    // 雲の作業 RT は解像度依存。`targets = {}` で握ったまま忘れると漏れるので先に返す。
    targets.cloudRT.Release(resources);
    targets.waterSceneColorRT.Release(resources);
    targets.waterSceneDepthRT.Release(resources);
    targets.waterMediumAtlasRT.Release(resources);
    targets.waterInterfaceRT.Release(resources);
    targets.waterMediumTablePool.ReleaseAll(resources);
    targets.particleSceneColorRT.Release(resources);
    targets.particleOverdrawRT.Release(resources);
    targets.particleReactiveRT.Release(resources);
    targets.causticsDepthRT.Release(resources);
    targets.cloudDepthRT.Release(resources);
    const auto nativeWidth = targets.nativeWidth;
    const auto nativeHeight = targets.nativeHeight;
    const auto output = targets.output;
    targets = {};
    targets.nativeWidth = nativeWidth;
    targets.nativeHeight = nativeHeight;
    targets.output = output;
    targets.exposureHistogram       = savedExposureHistogram;
    targets.exposureResult          = savedExposureResult;
    targets.exposureResetGeneration = savedExposureGeneration;
    targets.froxelScatter        = savedFroxelA;
    targets.froxelScatterHistory = savedFroxelB;
    targets.froxelIntegrated     = savedFroxelInt;
    targets.froxelGrid[0] = savedFroxelGrid[0];
    targets.froxelGrid[1] = savedFroxelGrid[1];
    targets.froxelGrid[2] = savedFroxelGrid[2];
    targets.froxelState   = savedFroxelState;
    targets.advancedGraphicsCB  = savedCB;
    targets.gbufferMaterialCB = savedMaterialCB;
    targets.prevViewProjection    = savedPrevVP;
    targets.invPrevViewProjection = savedPrevInvVP;
    targets.taaFrameIndex         = savedTaaIndex;
    targets.previousNearZ = savedNear;
    targets.previousFarZ = savedFar;
    targets.previousOrthographic = savedOrthographic;
}

}
void TaaHistoryResources::Prepare(ResourceManager& resources, uint32_t width, uint32_t height)
{
    // 個別に準備する利用元でも、解像度変更時には位相の確保を改めて試す。
    const auto* previous = resources.Get(m_colorA.Get());
    if (previous && (previous->GetWidth() != width || previous->GetHeight() != height)) {
        Disable();
    }

    if (!PrepareColorHistory(resources, width, height)) {
        return;
    }
    if (m_phaseAllocationFailed) {
        return;
    }
    if (!resources.Get(m_cycle.Get())) {
        m_cycle.Reset(resources.Buffers().CreateConstant(sizeof(TaaCycleCB)));
    }
    bool ready = resources.Get(m_cycle.Get()) != nullptr;
    for (const auto& phase : m_phases) {
        ready = ready && resources.Get(phase.Get()) != nullptr;
    }
    if (ready) {
        return;
    }

    // 途中までの位相履歴はローカル所有のまま返却し、基本の TAA に戻す。
    Invalidate();
    m_phases = {};
    if (TryCreatePhases(resources, width, height)) {
        return;
    }
    m_phaseAllocationFailed = true;
    FBZZ_LOG_WARN("TAA: phase history allocation failed; using the previous temporal resolve");
}

bool TaaHistoryResources::PrepareColorHistory(ResourceManager& resources, uint32_t width, uint32_t height)
{
    if (resources.Get(m_colorA.Get()) && resources.Get(m_colorB.Get())) {
        return true;
    }
    m_colorA.Reset();
    m_colorB.Reset();
    Invalidate();
    flip = false;

    // 色と深度は常に 2 組揃えて公開する。失敗時は途中までの資源を戻し、次のフレームで再試行する。
    OwnedResource<RenderTargetTag> first = resources.RenderTargets().Create(width, height, TAA_HISTORY_DESC);
    if (!resources.Get(first.Get())) {
        return false;
    }
    OwnedResource<RenderTargetTag> second = resources.RenderTargets().Create(width, height, TAA_HISTORY_DESC);
    if (!resources.Get(second.Get())) {
        return false;
    }
    m_colorA = std::move(first);
    m_colorB = std::move(second);
    return true;
}

bool TaaHistoryResources::TryCreatePhases(ResourceManager& resources, uint32_t width, uint32_t height)
{
    if (!resources.Get(m_cycle.Get())) {
        return false;
    }
    decltype(m_phases) pending;
    for (auto& phase : pending) {
        phase.Reset(resources.RenderTargets().Create(width, height, TAA_PHASE_DESC));
        if (!resources.Get(phase.Get())) {
            return false;
        }
    }
    m_phases = std::move(pending);
    return true;
}

void TaaHistoryResources::Disable()
{
    m_colorA.Reset();
    m_colorB.Reset();
    m_phases = {};
    m_cycle.Reset();
    m_phaseAllocationFailed = false;
    flip = false;
    Invalidate();
    previousDepthInputs.clear();
    currentDepthInputs.clear();
}

void TaaHistoryResources::Bind(RenderPassHandles& handles) const
{
    handles.taaHistoryA = m_colorA.Get();
    handles.taaHistoryB = m_colorB.Get();
    for (size_t phase = 0; phase < m_phases.size(); ++phase) {
        handles.taaRawHistory[phase] = m_phases[phase].Get();
    }
    handles.taaCycleCB = m_cycle.Get();
    handles.taaFlip = flip;
}

RenderResources::RenderResources(ResourceManager& resources) : m_resources(resources)
{
    m_ownerBinding.Bind(resources, *this);
}

RenderResources::~RenderResources()
{
    // メンバーの破棄より前に登録を外す。外す側の ReleaseResources は何度呼んでも安全。
    m_ownerBinding.Unbind();
}

void RenderResources::ReleaseResources(ResourceManager& resources)
{
    std::vector<uint32_t> keys;
    keys.reserve(m_views.size());
    for (const auto& entry : m_views) {
        keys.push_back(entry.first);
    }
    for (const uint32_t key : keys) {
        ReleaseView(key);
    }
    (void)resources;
}
bool RenderResources::PrepareFrame(const RenderSettings& settings)
{
    ResourceLifetime& lifetime = m_resources.Lifetime();

    // 機能ごとの持ち主は、最初に引いた時点で資源を作る。計画や描画が空の持ち主を見ないよう、ここで全部引いておく。
    const bool recreated = lifetime.AcquireOwnedSystem<CommonRenderResources>().PrepareFrame(m_resources);
    lifetime.AcquireOwnedSystem<ShadowResources>().Prepare(m_resources, settings);
    lifetime.AcquireOwnedSystem<PostProcessResources>().Prepare(m_resources, settings);
    lifetime.AcquireOwnedSystem<ParticleResources>().Prepare(m_resources);
    (void)lifetime.AcquireOwnedSystem<ProbeCaptureResources>();
    (void)lifetime.AcquireOwnedSystem<SkyResources>();
    (void)lifetime.AcquireOwnedSystem<ClusterLightResources>();
    (void)lifetime.AcquireOwnedSystem<VelocityResources>();
    (void)lifetime.AcquireOwnedSystem<SkinningComputeResources>();
    (void)lifetime.AcquireOwnedSystem<DeferredResources>();
    (void)lifetime.AcquireOwnedSystem<OutlineMaskResources>();
    (void)lifetime.AcquireOwnedSystem<VolumetricCloudResources>();
    (void)lifetime.AcquireOwnedSystem<FroxelFogResources>();
    (void)lifetime.AcquireOwnedSystem<DecalResources>();
    (void)lifetime.AcquireOwnedSystem<TrailResources>();
    return recreated;
}

void RenderResources::SetExperimentalFeaturesEnabled(bool enabled)
{
    if (m_experimentalFeaturesEnabled == enabled) {
        return;
    }
    m_experimentalFeaturesEnabled = enabled;
    if (enabled) {
        return;
    }
    for (auto& entry : m_views) {
        entry.second.extensionState.ReleaseAll(m_resources);
    }
    if (auto* common = m_resources.Lifetime().TryGetOwnedSystem<CommonRenderResources>()) {
        common->extensionState.ReleaseAll(m_resources);
    }
}
RenderViewResources& RenderResources::View(uint32_t key) { return m_views[key]; }
bool RenderResources::PrepareView(RenderViewResources& view, IRenderer& renderer,
    ResourceHandle<RenderTargetTag> outputRT, const RenderSettings& settings, bool needsStencil)
{
    view.output = outputRT;
    view.renderPlan = {};
    view.extensionState.BeginFrame();
    // 無効なパスの Execute は呼ばれないため、準備側で順応の失効を確定する。
    if (!settings.autoExposure.enabled || !settings.IsPassEnabled("AutoExposure")) {
        view.exposureResetGeneration = 0;
    }
    auto& resources = m_resources;
    if (!resources.Get(view.gbufferMaterialCB)) {
        view.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
    }
    auto& hdrRT                   = view.hdr;
    auto& ldrRT                   = view.ldr;
    auto& selectionMaskRT         = view.selectionMask;
    auto& outlineRT               = view.outline;
    auto& objectMaskRT           = view.objectMask;
    auto& customPostProcessRT     = view.customPostProcess;
    auto& upscaleSrcRT            = view.upscaleSrc;
    auto& gbufferRT               = view.gbuffer;
    auto& velocityRT              = view.velocity;
    auto& decalDepthRT            = view.decalDepth;
    auto& decalMaskRT             = view.decalMask;
    auto& bloomHalf               = view.bloomHalf;
    auto& bloomFull               = view.bloomFull;
    auto& ssaoRaw                 = view.ssaoRaw;
    auto& ssaoBlur                = view.ssaoBlur;
    auto& ssrResult               = view.ssrResult;
    auto& volumetricRaw           = view.volumetricRaw;
    auto& volumetricResult        = view.volumetricResult;
    auto& motionBlurResult        = view.motionBlurResult;
    auto& gtaoRaw                 = view.gtaoRaw;
    auto& gtaoBlur                = view.gtaoBlur;
    auto& contactShadowResult     = view.contactShadowResult;
    uint32_t& sHdrW               = view.width;
    uint32_t& sHdrH               = view.height;
    // advancedGraphicsCB はビュー別に生成する。
    // Reset 後は新しいビュー状態へ再生成する。
    if (!view.advancedGraphicsCB.IsValid()) {
        view.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(AdvancedGraphicsCB));
    }
    auto& advancedGraphicsCB = view.advancedGraphicsCB;
    // 自動露出。ヒストグラムは「読んだ後に自分でクリアする」設計なので初回だけ 0 が要る
    // (DEFAULT ヒープの初期内容は未定義)。
    if (!view.exposureHistogram.IsValid()) {
        const std::vector<uint32_t> zeros(kExposureHistogramBins, 0u);
        view.exposureHistogram = resources.Buffers().CreateRWStructured(
            zeros.data(), kExposureHistogramBins, static_cast<uint32_t>(sizeof(uint32_t)));
    }
    if (!view.exposureResult.IsValid()) {
        // 負値は「まだ順応していない」の印。CS 側が reset と同じ扱いで拾う。
        const float initial = -1.0f;
        view.exposureResult =
            resources.Buffers().CreateRWStructured(&initial, 1, static_cast<uint32_t>(sizeof(float)));
    }

    // 出力先の実寸。UI はこの寸法で描く (描画スケールの影響を受けない)。
    auto& nativeW = view.nativeWidth;
    auto& nativeH = view.nativeHeight;
    // 内部解像度と出力先の実寸が食い違うフレームか。UpscalePass の要否そのもの。
    auto& needsUpscale = view.needsUpscale;
    {
        FBZZ_PROFILE_SCOPE("RenderSystem::ResizeRenderTargets");
        const auto* output = resources.Get(outputRT);
        nativeW = output ? output->GetWidth()  : renderer.GetWidth();
        nativeH = output ? output->GetHeight() : renderer.GetHeight();
        if (nativeW == 0 || nativeH == 0) {
            return false;
        }

        // 内部描画解像度。ここで倍率を掛ければ中間 RT もビューポートも texelSize も追従する。
        // 実寸へ戻すのは UpscalePass ただ 1 つ。ポストの各段が outputRT へ直接書くと、
        // その段だけが実寸で走り、描画スケールで浮かせたはずのコストが最後に戻ってくる。
        uint32_t curW = 0;
        uint32_t curH = 0;
        renderer::ResolveRenderResolution(nativeW, nativeH, settings.renderScale, curW, curH);
        if (curW == 0 || curH == 0) {
            return false;
        }
        if (!hdrRT.IsValid() || sHdrW != curW || sHdrH != curH)
        {
            // 全画面ポストの中継先。深度テストも深度書き込みもしないので深度を持たない。
            // 深度が要るのは «ジオメトリを描く RT» と «深度を SRV で読まれる RT» の 2 つだけで、
            // 中継先はどちらでもない。1080p で 1 枚 8MB、ビューごとに 7 枚ぶん浮く。
            constexpr renderer::RenderTargetDesc kPostChainRT{
                1, renderer::Format::RGBA16F, false };
            // カメラ視点の深度を持つ RT は Reversed-Z。GPU へ渡す射影 (Camera::GetGpuProjectionMatrix) と対。
            const auto cameraDepthRT = renderer::CameraDepthTargetDesc;

            ReleaseRenderViewResources(view, resources);
            auto hdrDescription = cameraDepthRT(1);
            hdrDescription.withStencil = needsStencil;
            hdrRT = resources.RenderTargets().Create(curW, curH, hdrDescription);
            // 選択マスクと輪郭マスクはジオメトリを描き、深度も読まれる。
            selectionMaskRT = resources.RenderTargets().Create(curW, curH, cameraDepthRT(1));
            outlineRT       = resources.RenderTargets().Create(curW, curH, kPostChainRT);
            objectMaskRT   = resources.RenderTargets().Create(curW, curH, cameraDepthRT(1));
            customPostProcessRT[0] = resources.RenderTargets().Create(curW, curH, kPostChainRT);
            customPostProcessRT[1] = resources.RenderTargets().Create(curW, curH, kPostChainRT);
            gbufferRT       = resources.RenderTargets().Create(curW, curH, cameraDepthRT(GBUFFER_COLOR_COUNT));
            velocityRT      = resources.RenderTargets().Create(curW, curH, cameraDepthRT(1));
            decalDepthRT    = resources.RenderTargets().Create(curW, curH, cameraDepthRT(0));
            decalMaskRT     = resources.RenderTargets().Create(curW, curH, 1);
            // Bloom のミップ連鎖。段ごとに 1/2、1 まで来たら以降は同寸法のまま確保する。
            // ダウンサンプル用と足し戻し用の 2 系統。足し戻しは「1 段小さいぼけ + 自分の段の元」
            // を読んで書くので、読みながら書けない以上は書き先を分ける必要がある。
            for (uint32_t i = 0; i < kBloomMipCount; ++i) {
                // 2, 4, 8, 16, 32
                const uint32_t div = 2u << i;
                const uint32_t mw = (std::max)(1u, curW / div);
                const uint32_t mh = (std::max)(1u, curH / div);
                view.bloomChain[i]   = resources.RenderTargets().CreateComputeTexture(mw, mh);
                view.bloomUpChain[i] = resources.RenderTargets().CreateComputeTexture(mw, mh);
            }
            bloomHalf       = view.bloomChain[0];
            bloomFull       = resources.RenderTargets().CreateComputeTexture(curW, curH);

            // スクリーン空間の反射とモーションブラーは描画解像度で出力する。
            ssrResult           = resources.RenderTargets().CreateComputeTexture(curW, curH);
            motionBlurResult    = resources.RenderTargets().CreateComputeTexture(curW, curH);

            // AO と接触影は半解像度で確保し、描画解像度のパスで線形補間する。
            constexpr uint32_t AO_RESOLUTION_DIVISOR = 2;
            const uint32_t halfWidth = (std::max)(1u, curW / AO_RESOLUTION_DIVISOR);
            const uint32_t halfHeight = (std::max)(1u, curH / AO_RESOLUTION_DIVISOR);
            ssaoRaw         = resources.RenderTargets().CreateComputeTexture(halfWidth, halfHeight);
            ssaoBlur        = resources.RenderTargets().CreateComputeTexture(halfWidth, halfHeight);
            gtaoRaw         = resources.RenderTargets().CreateComputeTexture(halfWidth, halfHeight);
            gtaoBlur        = resources.RenderTargets().CreateComputeTexture(halfWidth, halfHeight);
            contactShadowResult = resources.RenderTargets().CreateComputeTexture(halfWidth, halfHeight);

            sHdrW = curW;
            sHdrH = curH;
        }

        // 同じ解像度で点光源を有効にした場合は HDR だけを昇格し、他の履歴を保つ。
        const auto* hdrTarget = resources.Get(hdrRT);
        if (needsStencil && hdrTarget && !hdrTarget->HasStencil()) {
            auto description = CameraDepthTargetDesc(1);
            description.withStencil = true;
            const auto replacement = resources.RenderTargets().Create(curW, curH, description);
            if (!replacement.IsValid()) {
                return false;
            }
            resources.Release(hdrRT);
            hdrRT = replacement;
        }
        const bool sampledTaa = settings.IsTaaActive() && settings.UsesClusteredLighting()
            && settings.clustered.manyLights && !settings.clustered.forceAllLights;
        const uint32_t compositeColorCount = sampledTaa ? 2u : 1u;
        const auto* compositeTarget = resources.Get(ldrRT);
        if (!compositeTarget || compositeTarget->GetColorCount() != compositeColorCount) {
            if (ldrRT.IsValid()) {
                resources.Release(ldrRT);
            }
            // 確率照明の TAA だけ露出済み HDR 面を追加し、通常描画には追加面を持たせない。
            ldrRT = resources.RenderTargets().Create(curW, curH,
                {compositeColorCount, renderer::Format::RGBA16F, false});
            view.taa.Invalidate();
        }
        const uint32_t volumeDivisor = settings.UsesClusteredLighting() && settings.clustered.manyLights
            && !settings.clustered.forceAllLights ? 4u : 2u;
        const uint32_t volumeWidth = (curW + volumeDivisor - 1u) / volumeDivisor;
        const uint32_t volumeHeight = (curH + volumeDivisor - 1u) / volumeDivisor;
        // 無効時は積分・再構成用 UAV を確保しない。同寸法での切替でも前回の結果を失効させる。
        if (settings.IsVolumetricLightActive()) {
            const auto* volumeTexture = resources.Get(volumetricRaw);
            if (!volumeTexture || volumeTexture->GetWidth() != volumeWidth || volumeTexture->GetHeight() != volumeHeight) {
                if (volumetricRaw.IsValid()) {
                    resources.Release(volumetricRaw);
                }
                volumetricRaw = resources.RenderTargets().CreateComputeTexture(volumeWidth, volumeHeight);
            }
            const auto* volumeResult = resources.Get(volumetricResult);
            if (!volumeResult || volumeResult->GetWidth() != curW || volumeResult->GetHeight() != curH) {
                if (volumetricResult.IsValid()) {
                    resources.Release(volumetricResult);
                }
                volumetricResult = resources.RenderTargets().CreateComputeTexture(curW, curH);
            }
        } else {
            if (volumetricRaw.IsValid()) {
                resources.Release(volumetricRaw);
            }
            if (volumetricResult.IsValid()) {
                resources.Release(volumetricResult);
            }
            volumetricRaw = {};
            volumetricResult = {};
        }
        // FXAA や AA 無効時は TAA の色・深度履歴を持たない。切替時は未初期化履歴を採用しない。
        if (settings.IsTaaActive()) {
            view.taa.Prepare(resources, curW, curH);
        } else {
            view.taa.Disable();
        }
        // アップスケール元。等倍のときは 1 枚まるごと無駄なので持たない。
        // 上のリサイズ判定とは別に見る: 内部解像度は kMinRenderWidth で床に張り付くので、
        // 出力先だけが動いて curW/curH が変わらないフレームがある。そこで倍率が等倍を
        // またぐと、必要な RT が無いまま UpscalePass だけが登録される。
        needsUpscale = (sHdrW != nativeW) || (sHdrH != nativeH);
        if (needsUpscale) {
            if (!upscaleSrcRT.IsValid()) {
                upscaleSrcRT = resources.RenderTargets().Create(
                    sHdrW, sHdrH,
                    renderer::RenderTargetDesc{ 1, renderer::Format::RGBA16F, false });
            }
        } else if (upscaleSrcRT.IsValid()) {
            resources.Release(upscaleSrcRT);
            upscaleSrcRT = {};
        }

        // フロクセル霧のボリューム。解像度ではなくグリッド寸法で作り直す。
        // リサイズのたびに 14MB を作り直すとフレームが飛び、履歴が切れて霧が暗転する。
        // 無効化しても解放しないのは、切り戻した瞬間に確保が走るのを避けるため。
        if (settings.froxelFog.enabled) {
            const uint32_t fx = (std::max)(settings.froxelFog.gridX, 1u);
            const uint32_t fy = (std::max)(settings.froxelFog.gridY, 1u);
            const uint32_t fz = (std::max)(settings.froxelFog.gridZ, 1u);
            if (view.froxelGrid[0] != fx || view.froxelGrid[1] != fy
                || view.froxelGrid[2] != fz
                || !view.froxelScatter.IsValid()
                || !view.froxelScatterHistory.IsValid()
                || !view.froxelIntegrated.IsValid()) {
                if (view.froxelScatter.IsValid()) {
                    resources.Release(view.froxelScatter);
                }
                if (view.froxelScatterHistory.IsValid()) {
                    resources.Release(view.froxelScatterHistory);
                }
                if (view.froxelIntegrated.IsValid()) {
                    resources.Release(view.froxelIntegrated);
                }
                view.froxelGrid[0] = fx;
                view.froxelGrid[1] = fy;
                view.froxelGrid[2] = fz;
                view.froxelScatter        = resources.RenderTargets().CreateComputeTexture3D(fx, fy, fz);
                view.froxelScatterHistory = resources.RenderTargets().CreateComputeTexture3D(fx, fy, fz);
                view.froxelIntegrated     = resources.RenderTargets().CreateComputeTexture3D(fx, fy, fz);
                // 中身が未初期化の 2 枚を「前フレーム」として読ませない。
                view.froxelState.grid[0] = 0u;
                view.froxelState.grid[1] = 0u;
                view.froxelState.grid[2] = 0u;
            }
        }
    }

    return view.hdr.IsValid() && view.ldr.IsValid();
}
RenderResources& ResourceManager::Rendering()
{
    // 描画状態の実体は Features が定義するため、Manager への取り付けもここで行う (RHI は IRenderStateOwner しか知らない)。
    if (!m_renderState) {
        m_renderState = std::make_unique<RenderResources>(*this);
    }
    return static_cast<RenderResources&>(*m_renderState);
}

void RenderResources::ReleaseView(uint32_t key)
{
    const auto found = m_views.find(key);
    if (found == m_views.end()) {
        return;
    }
    auto& view = found->second;
    view.output = {};
    ReleaseRenderViewResources(view, m_resources);
    m_resources.Release(view.advancedGraphicsCB);
    m_resources.Release(view.gbufferMaterialCB);
    m_resources.Release(view.exposureHistogram);
    m_resources.Release(view.exposureResult);
    m_resources.Release(view.froxelScatter);
    m_resources.Release(view.froxelScatterHistory);
    m_resources.Release(view.froxelIntegrated);
    m_views.erase(found);
}
void RenderResources::ReleaseOutput(ResourceHandle<RenderTargetTag> output)
{
    if (!output.IsValid()) {
        return;
    }
    std::vector<uint32_t> keys;
    for (const auto& [key, view] : m_views) {
        if (view.output == output) {
            keys.push_back(key);
        }
    }
    for (uint32_t key : keys) {
        ReleaseView(key);
    }
}
void RenderResources::BindPassHandles(RenderViewResources& view, RenderPassHandles& handles)
{
    auto& resources = m_resources;
    if (!resources.Get(view.gbufferMaterialCB)) {
        view.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
    }
    handles.gbufferMaterialCB = view.gbufferMaterialCB;

    // 機能ごとの持ち主が持つ非所有ハンドルを、このビューの RenderPassHandles へ書く。
    // 持ち主はここで引いた時点で資源を作る。Reset の後は持ち主が作り直しているので、世代は見ない。
    ResourceLifetime& lifetime = resources.Lifetime();
    lifetime.AcquireOwnedSystem<CommonRenderResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ShadowResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ProbeCaptureResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<SkyResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ClusterLightResources>().Bind(resources, handles);
    lifetime.AcquireOwnedSystem<VelocityResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<SkinningComputeResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<DeferredResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<OutlineMaskResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<PostProcessResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<VolumetricCloudResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<FroxelFogResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<DecalResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<ParticleResources>().Bind(handles);
    lifetime.AcquireOwnedSystem<TrailResources>().Bind(handles);
    auto& hdrRT                   = view.hdr;
    auto& ldrRT                   = view.ldr;
    auto& selectionMaskRT         = view.selectionMask;
    auto& outlineRT               = view.outline;
    auto& objectMaskRT           = view.objectMask;
    auto& customPostProcessRT     = view.customPostProcess;
    auto& upscaleSrcRT            = view.upscaleSrc;
    auto& gbufferRT               = view.gbuffer;
    auto& velocityRT              = view.velocity;
    auto& decalDepthRT            = view.decalDepth;
    auto& decalMaskRT             = view.decalMask;
    auto& bloomHalf               = view.bloomHalf;
    auto& bloomFull               = view.bloomFull;
    auto& ssaoRaw                 = view.ssaoRaw;
    auto& ssaoBlur                = view.ssaoBlur;
    auto& ssrResult               = view.ssrResult;
    auto& volumetricResult        = view.volumetricResult;
    auto& motionBlurResult        = view.motionBlurResult;
    auto& gtaoRaw                 = view.gtaoRaw;
    auto& gtaoBlur                = view.gtaoBlur;
    auto& contactShadowResult     = view.contactShadowResult;
    uint32_t& sHdrW               = view.width;
    uint32_t& sHdrH               = view.height;
    auto& advancedGraphicsCB = view.advancedGraphicsCB;
    // RenderPassHandles を組み立て

    // selectionMaskRT / outlineRT はハンドルを配らない。
    // 名前 ("SelectionMask" / "Outline") から res.Target() で引く (登録簿を参照)。
    handles.customPostProcessRT[0] = customPostProcessRT[0];
    handles.customPostProcessRT[1] = customPostProcessRT[1];
    for (uint32_t i = 0; i < kBloomMipCount; ++i) {
        handles.bloomChain[i]     = view.bloomChain[i];
        handles.bloomUpChain[i]   = view.bloomUpChain[i];
        handles.bloomChainWidth[i]  = (std::max)(1u, sHdrW / (2u << i));
        handles.bloomChainHeight[i] = (std::max)(1u, sHdrH / (2u << i));
    }
    handles.bloomHalf         = bloomHalf;
    handles.ssaoRaw           = ssaoRaw;
    handles.waterMediumAtlasRT = &view.waterMediumAtlasRT;
    handles.waterInterfaceRT = &view.waterInterfaceRT;
    handles.exposureHistogram   = view.exposureHistogram;
    handles.exposureResult      = view.exposureResult;
    handles.exposureResetGeneration = view.exposureResetGeneration;
    handles.cloudRT             = &view.cloudRT;
    handles.waterSceneColorRT   = &view.waterSceneColorRT;
    handles.waterSceneDepthRT   = &view.waterSceneDepthRT;
    handles.cloudDepthRT        = &view.cloudDepthRT;
    handles.particleSceneColorRT = &view.particleSceneColorRT;
    handles.particleOverdrawRT   = &view.particleOverdrawRT;
    handles.particleReactiveRT   = &view.particleReactiveRT;
    handles.causticsDepthRT      = &view.causticsDepthRT;

    // 散乱ボリュームは 2 枚をフレームごとに入れ替える。Inject が scatter へ書きながら
    // history を読むので、同じテクスチャを UAV と SRV に同時に張れない。
    // 向きもビュー別。static だと 1 フレームに 2 回反転し、互いの履歴を読み合う。
    view.froxelState.ping = !view.froxelState.ping;
    handles.froxelScatter        = view.froxelState.ping
                                     ? view.froxelScatter : view.froxelScatterHistory;
    handles.froxelScatterHistory = view.froxelState.ping
                                     ? view.froxelScatterHistory : view.froxelScatter;
    handles.froxelIntegrated  = view.froxelIntegrated;
    handles.decalMaskRT       = decalMaskRT;
    handles.lightProbeSH[0]             = {};
    handles.lightProbeSH[1]             = {};
    handles.lightProbeVisibility[0]     = {};
    handles.lightProbeVisibility[1]     = {};

    // Advanced Graphics ハンドルを passHandles に束縛
    handles.advancedGraphicsCB   = advancedGraphicsCB;
    // SSR
    handles.ssrResult            = ssrResult;
    // Volumetric Lighting
    handles.volumetricResult     = volumetricResult;
    // TAA (ping-pong)
    view.taa.Bind(handles);
    // Motion Blur
    handles.motionBlurResult     = motionBlurResult;
    // GTAO
    handles.gtaoRaw              = gtaoRaw;
}

}
