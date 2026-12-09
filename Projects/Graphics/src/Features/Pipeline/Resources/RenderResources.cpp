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
    // ビューが持つ描画資源 (描画先テクスチャ・計算用バッファなど) をすべて GPU から解放して、ビューの状態を初期値に戻す。
    // 呼ばれる時期: 画面サイズが変わって作り直すとき、またはビューを破棄するとき。
    // 例外: 画面サイズに依存しない資源 (露出の順応、フロクセル霧の体積、前フレームの行列、定数バッファ) は、作り直すと見た目が乱れるので、いったん退避して戻す。
    // transient RT も同じ Viewport 寿命に属するため、固定 RT より先に明示解放する。
    // 描画グラフが持つ資源 (一時的な描画先を含む) を先に返す。
    targets.pipeline.ReleaseViewResources(resources);
    targets.staticShadowAtlas.Release(resources);
    targets.staticPunctualShadowAtlas.Release(resources);
    targets.staticPunctualShadowReady = 0;
    targets.extensionState.ReleaseAll(resources);
    // ビューが持つ描画先 (HDR・LDR・マスク・GBuffer・速度など) を、有効なものだけ 1 つずつ解放する。IsValid は「まだ作られている」の確認。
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
    // ブルームのミップ連鎖 (縮小したテクスチャの列) を、ダウンサンプル用・足し戻し用の 2 系統とも解放する。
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
    // ここから、解像度に依存しない資源や履歴を一時的に変数へ退避する。後で `targets = {}` で全部初期化したあとに戻す。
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
    // 画面サイズに依存する作業用の描画先 (雲・水・パーティクル・コースティクス) は、`targets = {}` で参照だけ失う前に返す。返さないと GPU 資源が漏れる。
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
    // 出力先の大きさと出力先ハンドルだけは保ったまま、残りを初期値へ戻し、退避したものを書き戻す。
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
    // TAA (時間をまたぐアンチエイリアス) の履歴テクスチャ (前フレームの色・深度、位相別の色) を、画面サイズに合わせて用意する。
    // 呼ばれる時期: TAA が有効なビューの準備で、フレームごと。履歴が足りなければ作り直し、位相履歴の確保に失敗したら基本の TAA だけで動く。
    // 個別に準備する利用元でも、解像度変更時には位相の確保を改めて試す。
    // 画面サイズが変わっていたら、古いサイズの履歴は使えないので全部捨てる。
    const auto* previous = resources.Get(m_colorA.Get());
    if (previous && (previous->GetWidth() != width || previous->GetHeight() != height)) {
        Disable();
    }

    // まず基本の履歴 (色と深度の 2 組) を用意する。失敗したら今フレームは諦める。
    if (!PrepareColorHistory(resources, width, height)) {
        return;
    }
    if (m_phaseAllocationFailed) {
        return;
    }
    // 位相履歴 (数フレームぶんの未蓄積の色) と、その定数バッファを用意する。全部そろっていれば何もしない。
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

    // 途中までしかそろっていないときは作り直す。確保できなければ「確保失敗」を覚えて、基本の TAA のまま動き続け、警告を出す。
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
    // TAA の基本の履歴 (色と深度を持つ 2 枚: ピンポン用) を用意する。すでに両方あれば何もしない。
    // 2 枚そろって初めて公開し、片方だけ作れたときは捨てて次のフレームで再試行する。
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
    // 位相履歴 (フレームごとに別の 1 枚を使う、未蓄積の色のテクスチャ群) をまとめて作る。1 枚でも失敗したら、1 枚も公開しない (false)。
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
    // TAA の履歴をすべて破棄する。TAA を使わない設定のときや、サイズが変わったときに呼ばれる。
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
    // 履歴テクスチャのハンドルと、ピンポンの向きを、描画パスが使う共有ハンドル表へ書く。
    handles.taaHistoryA = m_colorA.Get();
    handles.taaHistoryB = m_colorB.Get();
    for (size_t phase = 0; phase < m_phases.size(); ++phase) {
        handles.taaRawHistory[phase] = m_phases[phase].Get();
    }
    handles.taaCycleCB = m_cycle.Get();
    handles.taaFlip = flip;
}

void RenderResources::CreateResources(ResourceManager& resources)
{
    // 資源の持ち主として登録された時点で、ResourceManager を覚えておく。ここでは GPU 資源は作らない。
    // 作る資源は無い。ビューの準備・解放が使う Manager を、登録された時点で覚える。
    m_resources = &resources;
}

void RenderResources::ReleaseResources(ResourceManager& resources)
{
    // 管理しているすべてのビューを解放する。終了時やデバイスのリセット時に呼ばれる。
    std::vector<uint32_t> keys;
    keys.reserve(m_views.size());
    for (const auto& entry : m_views) {
        keys.push_back(entry.first);
    }
    for (const uint32_t key : keys) {
        ReleaseView(key);
    }
    // Reset・終了の後は作り直したのと同じ状態へ戻す (以前は Reset で持ち主ごと作り直していた)。
    m_experimentalFeaturesEnabled = false;
    (void)resources;
}
bool RenderResources::PrepareFrame(const RenderSettings& settings)
{
    // フレームの最初に、機能ごとの資源の持ち主 (影・ポストプロセス・パーティクルなど) を作って準備する。
    // 最初に引いた時点で資源が作られる仕組みなので、後の処理が「空の持ち主」を見ないよう、ここでまとめて引いておく。
    // 戻り値は、共通資源が作り直されたかどうか。
    ResourceManager& resources = Manager();
    ResourceLifetime& lifetime = resources.Lifetime();

    // 機能ごとの持ち主は、最初に引いた時点で資源を作る。計画や描画が空の持ち主を見ないよう、ここで全部引いておく。
    const bool recreated = lifetime.AcquireOwnedSystem<CommonRenderResources>().PrepareFrame(resources);
    lifetime.AcquireOwnedSystem<ShadowResources>().Prepare(resources, settings);
    lifetime.AcquireOwnedSystem<PostProcessResources>().Prepare(resources, settings);
    lifetime.AcquireOwnedSystem<ParticleResources>().Prepare(resources);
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
    // 実験機能の有効・無効を切り替える。無効にしたときは、実験機能が持つ状態を全ビューと共通資源から解放する。
    if (m_experimentalFeaturesEnabled == enabled) {
        return;
    }
    m_experimentalFeaturesEnabled = enabled;
    if (enabled) {
        return;
    }
    for (auto& entry : m_views) {
        entry.second.extensionState.ReleaseAll(Manager());
    }
    if (auto* common = Manager().Lifetime().TryGetOwnedSystem<CommonRenderResources>()) {
        common->extensionState.ReleaseAll(Manager());
    }
}
RenderViewResources& RenderResources::View(uint32_t key)
{
    // ビューの番号 (key) に対応する資源を返す。まだ無ければ新しく作る。
    return m_views[key];
}
bool RenderResources::PrepareView(RenderViewResources& view, const IRendererInfo& info,
    ResourceHandle<RenderTargetTag> outputRT, const RenderSettings& settings, bool needsStencil)
{
    // ビューの描画に必要な資源 (HDR・LDR・GBuffer・ブルーム・AO・SSR・体積光・アップスケール元・フロクセル霧など) を、画面サイズと設定に合わせて作る・作り直す。
    // 呼ばれる時期: ビューを描く前、フレームごと。サイズが変わっていないときは、ほとんど何もしない。
    // 戻り値: 描画できる状態 (HDR と LDR が有効) なら true。
    // 今フレームの出力先を記録し、描画計画をリセットする。
    view.output = outputRT;
    view.renderPlan = {};
    view.extensionState.BeginFrame();
    // 無効なパスの Execute は呼ばれないため、準備側で順応の失効を確定する。
    // 自動露出が無効な間は、露出の順応状態を捨てる (再び有効にしたとき、その場の明るさに合わせ直せるように)。
    if (!settings.autoExposure.enabled || !settings.IsPassEnabled("AutoExposure")) {
        view.exposureResetGeneration = 0;
    }
    auto& resources = Manager();
    // GBuffer 用の材質の定数バッファ (96 バイト) が無ければ作る。
    if (!resources.Get(view.gbufferMaterialCB)) {
        view.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
    }
    // 長い名前を短くするための参照 (別名)。この下に、ビューが持つ資源への別名が続く。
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
    // 拡張グラフィックスの設定を GPU へ渡す定数バッファは、ビューごとに持つ。無ければ作る。
    // advancedGraphicsCB はビュー別に生成する。
    // Reset 後は新しいビュー状態へ再生成する。
    if (!view.advancedGraphicsCB.IsValid()) {
        view.advancedGraphicsCB = resources.Buffers().CreateConstant(sizeof(AdvancedGraphicsCB));
    }
    auto& advancedGraphicsCB = view.advancedGraphicsCB;
    // 自動露出。ヒストグラムは「読んだ後に自分でクリアする」設計なので初回だけ 0 が要る
    // (DEFAULT ヒープの初期内容は未定義)。
    // 自動露出のバッファを作る。ヒストグラム (明るさの分布表) は 0 で初期化し、結果は -1 (まだ順応していない) の印で初期化する。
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
        // ここから画面サイズの確認と、描画先の作り直し。
        FBZZ_PROFILE_SCOPE("RenderSystem::ResizeRenderTargets");
        const auto* output = resources.Get(outputRT);
        // 出力先の実際の大きさ (描画スケールを適用する前の画面の大きさ)。大きさが 0 なら描けないので終了する。
        nativeW = output ? output->GetWidth()  : info.GetWidth();
        nativeH = output ? output->GetHeight() : info.GetHeight();
        if (nativeW == 0 || nativeH == 0) {
            return false;
        }

        // 内部描画解像度。ここで倍率を掛ければ中間 RT もビューポートも texelSize も追従する。
        // 実寸へ戻すのは UpscalePass ただ 1 つ。ポストの各段が outputRT へ直接書くと、
        // その段だけが実寸で走り、描画スケールで浮かせたはずのコストが最後に戻ってくる。
        uint32_t curW = 0;
        uint32_t curH = 0;
        // 描画スケール (内部解像度の倍率) を掛けた、内部の描画解像度を求める。
        renderer::ResolveRenderResolution(nativeW, nativeH, settings.renderScale, curW, curH);
        if (curW == 0 || curH == 0) {
            return false;
        }
        // HDR が無い、または内部解像度が変わったときだけ、描画先をすべて作り直す。
        if (!hdrRT.IsValid() || sHdrW != curW || sHdrH != curH)
        {
            // 全画面ポストの中継先。深度テストも深度書き込みもしないので深度を持たない。
            // 深度が要るのは «ジオメトリを描く RT» と «深度を SRV で読まれる RT» の 2 つだけで、
            // 中継先はどちらでもない。1080p で 1 枚 8MB、ビューごとに 7 枚ぶん浮く。
            // 全画面ポストの中継先の形式。RGBA16F は 16 ビット浮動小数の 4 成分で、HDR の明るさを保てる。深度は不要 (描くのは全画面の 1 枚だけ) なので持たない。
            constexpr renderer::RenderTargetDesc kPostChainRT{
                1, renderer::Format::RGBA16F, false };
            // カメラ視点の深度を持つ RT は Reversed-Z。GPU へ渡す射影 (Camera::GetGpuProjectionMatrix) と対。
            const auto cameraDepthRT = renderer::CameraDepthTargetDesc;

            // いったん古い描画先をすべて返して、新しいサイズで作り直す。
            ReleaseRenderViewResources(view, resources);
            // HDR の描画先。カメラ視点の深度を持ち、必要ならステンシル (描画範囲の印を書ける面) も持つ。
            auto hdrDescription = cameraDepthRT(1);
            hdrDescription.withStencil = needsStencil;
            hdrRT = resources.RenderTargets().Create(curW, curH, hdrDescription);
            // 選択マスクと輪郭マスクはジオメトリを描き、深度も読まれる。
            // 選択マスク・輪郭・物体マスク・カスタムポストプロセスの中継・GBuffer・速度・デカール (地面に貼る絵) の描画先を作る。
            selectionMaskRT = resources.RenderTargets().Create(curW, curH, cameraDepthRT(1));
            outlineRT       = resources.RenderTargets().Create(curW, curH, kPostChainRT);
            objectMaskRT   = resources.RenderTargets().Create(curW, curH, cameraDepthRT(1));
            customPostProcessRT[0] = resources.RenderTargets().Create(curW, curH, kPostChainRT);
            customPostProcessRT[1] = resources.RenderTargets().Create(curW, curH, kPostChainRT);
            gbufferRT       = resources.RenderTargets().Create(curW, curH, cameraDepthRT(GBUFFER_COLOR_COUNT));
            velocityRT      = resources.RenderTargets().Create(curW, curH, cameraDepthRT(1));
            decalDepthRT    = resources.RenderTargets().Create(curW, curH, cameraDepthRT(0));
            decalMaskRT     = resources.RenderTargets().Create(curW, curH, 1);
            // ブルームのミップ連鎖を作る。段ごとに幅と高さが 1/2, 1/4, ... になる (最小 1)。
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
            // SSR とモーションブラーの結果は、描画解像度の Compute 用テクスチャ (UAV で書けるテクスチャ) にする。
            ssrResult           = resources.RenderTargets().CreateComputeTexture(curW, curH);
            motionBlurResult    = resources.RenderTargets().CreateComputeTexture(curW, curH);

            // AO と接触影は半解像度で確保し、描画解像度のパスで線形補間する。
            // AO と接触影は、縦横半分の解像度で作る (計算量を 1/4 にするため)。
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
        // すでに HDR があるが、ステンシルが必要になった場合は、HDR だけを作り直して差し替える (ほかの履歴は残す)。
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
        // ライトが多数ある確率的な照明 (サンプリング) と TAA を併用するときだけ、LDR に追加の色面 (露出済み HDR) を持たせる。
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
        // 体積光の積分は、画面より小さな解像度で行う (多数ライトのときは 1/4、通常は 1/2)。
        const uint32_t volumeDivisor = settings.UsesClusteredLighting() && settings.clustered.manyLights
            && !settings.clustered.forceAllLights ? 4u : 2u;
        const uint32_t volumeWidth = (curW + volumeDivisor - 1u) / volumeDivisor;
        const uint32_t volumeHeight = (curH + volumeDivisor - 1u) / volumeDivisor;
        // 無効時は積分・再構成用 UAV を確保しない。同寸法での切替でも前回の結果を失効させる。
        // 体積光が有効なときだけ、積分用と結果用の Compute 用テクスチャを確保する。無効なら解放する。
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
        // TAA が有効なときだけ履歴を用意し、無効なら捨てる (古い履歴を誤って使わないため)。
        if (settings.IsTaaActive()) {
            view.taa.Prepare(resources, curW, curH);
        } else {
            view.taa.Disable();
        }
        // 内部解像度と出力の大きさが違うとき (描画スケールが 1 でないとき) だけ、アップスケール用の入力テクスチャを持つ。等倍なら不要なので解放する。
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
        // フロクセル霧の 3D テクスチャ (散乱・散乱の履歴・積分結果) は、格子の大きさが変わったときだけ作り直す。画面サイズが変わっても作り直さない。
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

    // 最低限、HDR と LDR が作れていれば、描ける状態として true を返す。
    return view.hdr.IsValid() && view.ldr.IsValid();
}
void RenderResources::ReleaseView(uint32_t key)
{
    // ビューの番号に対応する資源をすべて解放して、管理表から取り除く。
    const auto found = m_views.find(key);
    if (found == m_views.end()) {
        return;
    }
    auto& view = found->second;
    view.output = {};
    ResourceManager& resources = Manager();
    ReleaseRenderViewResources(view, resources);
    resources.Release(view.advancedGraphicsCB);
    resources.Release(view.gbufferMaterialCB);
    resources.Release(view.exposureHistogram);
    resources.Release(view.exposureResult);
    resources.Release(view.froxelScatter);
    resources.Release(view.froxelScatterHistory);
    resources.Release(view.froxelIntegrated);
    m_views.erase(found);
}
void RenderResources::OnRenderTargetReleased(ResourceHandle<RenderTargetTag> output)
{
    // 出力先のテクスチャが解放されたときに呼ばれ、その出力先を使っていたビューをすべて解放する (解放済みの出力先を参照し続けないため)。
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
    // ビューの資源と、機能ごとの持ち主 (影・ポストプロセスなど) の資源を、描画パスが使う共有ハンドル表 (RenderPassHandles) へ書き込む。
    // パスは所有者を知らなくても、この表からテクスチャやバッファのハンドルを取り出せる。
    // 呼ばれる時期: ビューの描画の準備で、毎フレーム。
    auto& resources = Manager();
    if (!resources.Get(view.gbufferMaterialCB)) {
        view.gbufferMaterialCB = resources.Buffers().CreateConstant(96);
    }
    handles.gbufferMaterialCB = view.gbufferMaterialCB;

    // 機能ごとの持ち主が持つ非所有ハンドルを、このビューの RenderPassHandles へ書く。
    // 持ち主はここで引いた時点で資源を作る。Reset の後は持ち主が作り直しているので、世代は見ない。
    ResourceLifetime& lifetime = resources.Lifetime();
    // 各機能の持ち主を引き、ハンドル表へ書かせる。持ち主は引いた時点で資源を作る。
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
    // 長い名前を短くするための参照 (別名)。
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
    // ブルームのミップ連鎖の各段のハンドルと大きさ (1/2, 1/4, ... 最小 1) を渡す。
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
    // フロクセル霧の 2 枚の散乱テクスチャは、フレームごとに役割 (今フレームに書く側・前フレームの履歴) を入れ替える。同じテクスチャを書き込みと読み取りに同時には使えないため。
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
    // 拡張グラフィックス・SSR・体積光・モーションブラー・GTAO の資源のハンドルを渡す。TAA の履歴はそのクラスに任せる。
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
