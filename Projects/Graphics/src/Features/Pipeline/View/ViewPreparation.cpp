/// @file    ViewPreparation.cpp
/// @brief   ビュー別の準備 (ジッター・点光源・影のキャッシュ・スクリーン空間効果) と、描画後の状態の確定。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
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
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>

namespace fbzz::renderer {

namespace {

float HaltonRadicalInverse(uint32_t index, uint32_t base)
{
    // Halton 列 (指定した基数で index の桁を小数点の右へ反転して得る、0 以上 1 未満の値の列) の index 番目を返す。
    // 乱数より偏りが少なく、少ない回数で空間を均等に埋めるので、TAA のジッター (カメラの小さなずらし) に使う。
    const float inverseBase = 1.0f / static_cast<float>(base);
    float result = 0.0f;
    float fraction = inverseBase;
    while (index > 0u) {
        result += static_cast<float>(index % base) * fraction;
        index /= base;
        fraction *= inverseBase;
    }
    return result;
}

ClusterLightMode ResolvePunctualLightMode(const RenderViewInputs& context, const ResolvedRenderPlan& plan,
    bool buffersReady)
{
    // 点光源・スポットライトなどの扱い方を決める。
    // バッファが無い、または Unlit なら Legacy (古い固定長配列)、クラスターなしなら Linear (全部を順に走査)、
    // クラスターありなら多数ライト用の SAMPLED か通常の Clustered。
    if (!buffersReady || context.settings.IsUnlit()) {
        return ClusterLightMode::Legacy;
    }
    if (!plan.clusteredLighting) {
        return ClusterLightMode::Linear;
    }
    return context.settings.clustered.manyLights ? ClusterLightMode::SAMPLED : ClusterLightMode::Clustered;
}

} // namespace

void PrepareViewJitter(RenderViewInputs& context, RenderViewResources& view)
{
    // TAA のジッター (カメラの射影を毎フレーム 1 画素未満ずらす量) を決める。履歴と混ぜるときに、画素の内側のいろいろな位置を使えるので、輪郭が滑らかに収束する。
    // TAA が無効なら、ずれを 0 にして履歴も無効にする。
    // 呼ばれる時期: ビューの描画の準備で、毎フレーム。
    if (!context.settings.IsTaaActive() || view.width == 0u || view.height == 0u) {
        context.taaJitterNdcX = 0.0f;
        context.taaJitterNdcY = 0.0f;
        view.taaFrameIndex = 0u;
        view.taa.valid = false;
        return;
    }

    // 8 フレーム周期の Halton(2, 3) を ±0.5 ピクセルに写し、上向きの NDC へ変換する。
    // ずらし方は 8 フレームで 1 周する Halton 列 (基数 2 と 3) を使い、±0.5 画素の範囲を NDC (-1〜1 の正規化された画面座標) に直す。Y は上向きにそろえるため符号を反転する。
    constexpr uint32_t JITTER_PERIOD = 8;
    constexpr uint32_t VERTICAL_HALTON_BASE = 3;
    constexpr float PIXEL_CENTER_OFFSET = 0.5f;
    constexpr float NDC_SPAN = 2.0f;
    const uint32_t sampleIndex = view.taaFrameIndex % JITTER_PERIOD + 1u;
    const float offsetX = HaltonRadicalInverse(sampleIndex, 2u) - PIXEL_CENTER_OFFSET;
    const float offsetY = HaltonRadicalInverse(sampleIndex, VERTICAL_HALTON_BASE) - PIXEL_CENTER_OFFSET;
    context.taaJitterNdcX = NDC_SPAN * offsetX / static_cast<float>(view.width);
    context.taaJitterNdcY = -NDC_SPAN * offsetY / static_cast<float>(view.height);
    ++view.taaFrameIndex;
}

const char* ObjectMaskDisabledReason(
    ResourceManager& resources, const RenderSettings& settings, uint64_t frame)
{
    // 物体マスク (特定の物体だけを別の画像に描く仕組み) が使えない理由を文字列で返す。使えるなら nullptr。
    // 資源が作れていない、シェーダーが読めない、有効な要求が届いていない、のどれかをログで見分けるために使う。
    if (!OwnedHandle(resources, &OutlineMaskResources::selectionMaskPso).IsValid()) {
        return "selectionMaskPso is not created.";
    }
    if (!OwnedHandle(resources, &OutlineMaskResources::objectMaskShader).IsValid()
        && !OwnedHandle(resources, &OutlineMaskResources::objectMaskSkinnedShader).IsValid()) {
        return "Neither of the Pipeline/Mask shaders could be loaded.";
    }
    if (settings.selection.objectMaskRequests.empty()) {
        return "No requests have arrived (a different RenderSettings instance?).";
    }
    for (const auto& request : settings.selection.objectMaskRequests) {
        if (IsObjectMaskRequestLive(request, frame)) {
            return nullptr;
        }
    }
    return "Requests exist, but all of them are stale (submitted after rendering).";
}

StaticShadowCacheView PrepareViewDirectionalShadowCache(ResourceManager& resources, RenderViewResources& view,
    const DirectionalShadowCacheInput& input, PreparedShadows& shadows)
{
    // 方向ライトの影 (遠景カスケード) のキャッシュを準備する。遠くのカスケードは毎フレーム描き直さず、前の結果を数フレームに 1 回の頻度で使い回して、負荷を下げる。
    // キーが無ければキャッシュを使わず、アトラス (複数のテクスチャを 1 枚にまとめたもの) を解放する。使えるカスケードごとに、使い回してよいかを判定する。
    const auto& [camera, settings, shared, bounds, lightDirection, fit, key, frame] = input;
    StaticShadowCacheView result;
    auto& atlas = view.staticShadowAtlas;
    auto& cascades = view.shadowCascadeCaches;
    if (!key) {
        if (atlas.IsValid()) {
            atlas.Release(resources);
            cascades = {};
        }
        return result;
    }

    const uint32_t size = settings.shadow.mapResolution;
    if (atlas.Ensure(resources, size, size, 0)) {
        cascades = {};
    }
    if (!resources.Get(resources.RenderTargets().GetDepthTexture(atlas.Handle())) || !resources.Get(shared.depthCopyShader)) {
        atlas.Release(resources);
        cascades = {};
        shadows = PrepareShadows(camera, settings, bounds, lightDirection, {fit.distance, fit.bias});
        return result;
    }

    result.atlas = atlas.Handle();
    for (int index = std::min(2, shadows.count - 1); index < shadows.count; ++index) {
        result.cascadeMask |= 1u << index;
        if (PrepareShadowCascadeCache(cascades[index], shadows, camera, lightDirection, *key, {frame, index})) {
            result.reuseMask |= 1u << index;
        }
    }
    for (int index = 0; index < shadows.count; ++index) {
        result.contentKeys[index] = cascades[index].contentKey;
    }
    return result;
}

ScreenSpaceViewEffects PrepareScreenSpaceViewEffects(RenderViewInputs& context,
    const RenderViewResources& view, bool previewSelection, uint64_t frame)
{
    // 画面空間の効果 (SSAO・GTAO・接触影・選択の輪郭・物体マスク) が、このビューで使えるかを判定して、描画コンテキストへ反映する。
    // 資源 (シェーダー・テクスチャ) が揃っていない効果は無効にし、強さの値 (AO や接触影の強さ) を結果にまとめて返す。
    const auto& settings = context.settings;
    ResourceManager& resources = context.resources;
    const auto& opaque = view.renderPlan.rasterPlan;
    const bool screenSpaceReady = opaque.HasScreenSpaceInputs();
    context.isDeferred = opaque.UsesDeferredLighting();
    context.gbufferDepthReady = screenSpaceReady;
    context.taaActive = settings.IsTaaActive();
    // AO の供給者をここで 1 回だけ決める。GTAO は SSAO が無効な設定 (IsGtaoActive) でだけ選ばれるので、2 つは同時に選ばれない。
    // SSAO は設定に加え、シェーダーと GBuffer の深度がそろったときだけ選ぶ。
    const bool ssaoReady = screenSpaceReady && settings.postProcess.ambientOcclusion.enabled
        && OwnedHandle(resources, &PostProcessResources::ssaoShader).IsValid()
        && OwnedHandle(resources, &PostProcessResources::ssaoBlurShader).IsValid();
    context.aoProvider = AoProvider::NONE;
    if (settings.IsGtaoActive()) {
        context.aoProvider = AoProvider::GTAO;
    } else if (ssaoReady) {
        context.aoProvider = AoProvider::SSAO;
    }
    context.selectionOutlineEnabled = settings.selection.showOutline
        && (!settings.selection.selectedObjects.empty() || previewSelection)
        && OwnedHandle(resources, &OutlineMaskResources::selectionMaskPso).IsValid()
        && OwnedHandle(resources, &OutlineMaskResources::selectionOutlineShader).IsValid();

    ScreenSpaceViewEffects effects;
    effects.objectMaskDisabledReason = ObjectMaskDisabledReason(resources, settings, frame);
    context.objectMaskEnabled = effects.objectMaskDisabledReason == nullptr;
    // AO は GTAO が使えれば GTAO を優先し、無ければ SSAO を使う。
    // 実体はグラフの一時資源なので、ここでは論理名だけを決める (計画のあとに引き当てる)。
    context.screenAoResource = {};
    context.screenContactShadowResource = {};
    if (screenSpaceReady && settings.IsGtaoActive()) {
        context.screenAoResource = resname::GTAO_RESULT;
        effects.ambientOcclusionStrength = 1.0f;
    } else if (context.aoProvider == AoProvider::SSAO) {
        context.screenAoResource = resname::SSAO;
        effects.ambientOcclusionStrength = settings.postProcess.ambientOcclusion.intensity;
    }
    if (screenSpaceReady && settings.contactShadow.enabled) {
        context.screenContactShadowResource = resname::CONTACT_SHADOW_RESULT;
        effects.contactShadowStrength = 1.0f;
    }
    return effects;
}

void PrepareViewPunctualShadowCache(RenderViewInputs& context, RenderViewResources& view)
{
    // 点光源・スポットライトの静的な影 (動かない物だけの影) のキャッシュ用アトラスを用意する。静的な影は毎フレーム描き直さずに済む。
    // 必要な機能が使えない設定では、キャッシュを持たずに解放する。
    auto& atlas = view.staticPunctualShadowAtlas;
    const auto& lighting = context.Lighting();
    const auto shadows = std::span{lighting.punctualShadowViews}.first(lighting.punctualShadowViewCount);
    const bool useCache = context.info.GetCapabilities().depthRegionClear && context.settings.geometry.drawMode != GeometryDrawMode::MESH_SHADER && std::any_of(shadows.begin(), shadows.end(), [](const auto& shadow) { return shadow.cacheStaticDepth; });
    if (useCache) {
        const uint32_t size = lighting.punctualShadowResolution;
        if (atlas.Ensure(context.resources, size, size, 0)) {
            view.staticPunctualShadowReady = 0;
        }
        context.staticPunctualShadowCache.atlas = atlas.Handle();
        context.staticPunctualShadowCache.reuseMask = view.staticPunctualShadowReady;
        context.staticPunctualShadowCache.contentKeys = view.staticPunctualShadowKeys;
    } else if (atlas.IsValid()) {
        atlas.Release(context.resources);
        view.staticPunctualShadowReady = 0;
    }
}

void PrepareViewPunctualLighting(RenderViewInputs& context, const ResolvedRenderPlan& plan, uint64_t applicationFrame)
{
    // 点光源・スポットライトなどの GPU 用データを準備する。ライトの配列を GPU へ送り、クラスター (画面を小さな領域に分けた、ライトの管理) の定数を作る。
    // 呼ばれる時期: ビューの描画の準備で、毎フレーム。
    // 構造化バッファを使えないパスは固定長配列から形状ライトを読む。
    // 古い方式 (固定長の配列) は、面光源・球光源・チューブ光源を別の配列から読む。ここで、その配列を作る。
    context.Lighting().legacyShapedLightCount = 0;
    for (const auto& light : context.Lighting().punctualLights) {
        if (context.Lighting().legacyShapedLightCount >= kMaxLegacyShapedLights) {
            break;
        }
        const auto type = static_cast<PunctualLightType>(light.type);
        if (type == PunctualLightType::Area || type == PunctualLightType::Sphere || type == PunctualLightType::Tube) {
            context.Lighting().legacyShapedLights[context.Lighting().legacyShapedLightCount++] = light;
        }
    }

    const auto& cluster = ReadPart<ClusterLightResources>(context);
    const auto punctualLightBuffer = ReadPart<RenderViewResources>(context).punctualLightBuffer;
    const bool buffersReady = punctualLightBuffer.IsValid() && cluster.clusterCB.IsValid();
    const auto mode = ResolvePunctualLightMode(context, plan, buffersReady);
    const auto& settings = context.settings;
    context.Lighting().clusterLightMode = mode;
    context.Lighting().clusterDebugHeatmap = UsesClusterLightIndices(mode) && settings.clustered.debugHeatmap;
    if (!buffersReady) {
        return;
    }

    // ライトの配列を GPU のバッファへ送る。
    FBZZ_PROFILE_SCOPE("RenderSystem::LightBufferUpload");
    auto& resources = context.resources;
    const auto& lights = context.Lighting().punctualLights;
    if (!lights.empty()) {
        resources.Update(punctualLightBuffer, lights.data(), lights.size() * sizeof(PunctualLightGPU));
    }

    // クラスターの奥行き (Z) の分け方は、視点からの距離の対数に比例する (手前を細かく、奥を粗く)。
    // 近い面から遠い面までの距離の対数を、0〜GridZ (奥行きの分割数) に対応づける定数を求める。
    // log(viewZ) を線形変換し、近面を 0、クラスタ遠面を GridZ へ写す。
    constexpr float MIN_CLUSTER_NEAR_Z = 0.01f;
    constexpr float MIN_FAR_TO_NEAR_RATIO = 2.0f;
    const float nearZ = (std::max)(context.camera.m_near, MIN_CLUSTER_NEAR_Z);
    const float farZ = (std::max)((std::min)(context.camera.m_far, settings.clustered.maxDistance),
        nearZ * MIN_FAR_TO_NEAR_RATIO);
    const float logRatio = std::log(farZ / nearZ);
    // クラスターの定数を作る: 1 タイルの画素数、奥行きの対応づけ、ライトの扱い方、ライトの数、デバッグ表示の有無。
    ClusterConstantsCB constants{};
    constants.clusterTilePx[0] = static_cast<float>(context.width) / static_cast<float>(kClusterGridX);
    constants.clusterTilePx[1] = static_cast<float>(context.height) / static_cast<float>(kClusterGridY);
    constants.clusterSliceScale = static_cast<float>(kClusterGridZ) / logRatio;
    constants.clusterSliceBias = -static_cast<float>(kClusterGridZ) * std::log(nearZ) / logRatio;
    constants.clusterLightMode = static_cast<uint32_t>(mode);
    constants.punctualLightCount = static_cast<uint32_t>(lights.size());
    constants.clusterDebugMode = context.Lighting().clusterDebugHeatmap ? 1u : 0u;
    // 多数ライト (SAMPLED) のときは、毎フレーム一部のライトだけをランダムに選んで計算する。下位 6 ビットにサンプル数、残りに、TAA のとき毎フレーム変えるシードを入れる。
    if (mode == ClusterLightMode::SAMPLED) {
        // HLSL は下位 6 ビットをサンプル数、残りをフレームシードとして読む。
        constexpr uint32_t SAMPLE_COUNT_BITS = 6;
        constexpr uint32_t FRAME_SEED_MASK = UINT32_MAX >> SAMPLE_COUNT_BITS;
        constexpr int MAX_LIGHT_SAMPLES = 32;
        const uint32_t phase = settings.IsTaaActive() ? static_cast<uint32_t>(applicationFrame) & FRAME_SEED_MASK : 0u;
        const auto samples = static_cast<uint32_t>(std::clamp(settings.clustered.manyLightSamples, 1, MAX_LIGHT_SAMPLES));
        constants.manyLightControl = (phase << SAMPLE_COUNT_BITS) | samples;
    }
    // 定数を GPU へ書き込む。
    resources.Update(cluster.clusterCB, &constants, sizeof(constants));

    // 反射や捕捉の別視点には、メインカメラのクラスタ割り当てを使わず全数を走査する。
    // 反射やプローブの撮影のような別の視点では、メインカメラ用のクラスター割り当てが合わないので、全部のライトを順に走査する設定を別に作って渡す。
    ClusterConstantsCB linearConstants = constants;
    linearConstants.clusterLightMode = static_cast<uint32_t>(
        mode == ClusterLightMode::Legacy ? ClusterLightMode::Legacy : ClusterLightMode::Linear);
    linearConstants.clusterDebugMode = 0u;
    linearConstants.manyLightControl = 0u;
    resources.Update(cluster.clusterLinearCB, &linearConstants, sizeof(linearConstants));
}


void PrepareTaaProviderHistory(PassResources& passResources, ResourceManager& resources,
    const RenderScreenSpaceState& screenSpace, uint64_t frameStamp, const TAASettings& taa, RenderViewResources& view)
{
    // TAA の履歴が、前フレームから連続しているかを判定する。連続していなければ (描画方式・反射の有無・フレーム番号が飛んだ等) 履歴を捨てて、世代 (epoch) を進める。
    // 履歴を使う前に呼ばれる。連続していれば TAA の feedback (履歴をどれだけ混ぜるか) を設定に合わせて GPU へ書く。
    auto& history = view.taa.provider;
    // レイ反射と SSR の寄与は前段のパスの実行結果。TAA はそれらの後に走るので、ブラックボードから読む。
    const bool rayReflectionActive = passResources.Blackboard(bbkey::EXTERNAL_REFLECTION_OUTCOME) != ExternalReflectionOutcome::NOT_RECORDED;
    const bool screenReflectionActive = passResources.Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
    const bool changed = !history.valid || history.mode != view.renderPlan.effectiveMode
        || history.reflectionActive != rayReflectionActive
        || history.reflectionResolveActive != screenSpace.externalReflectionResolvePlanned
        || history.screenReflectionActive != screenReflectionActive
        || frameStamp <= history.frameStamp || frameStamp - history.frameStamp != 1;
    if (changed) {
        view.taa.valid = false;
        ++history.epoch;
    }
    history.mode = view.renderPlan.effectiveMode;
    history.reflectionActive = rayReflectionActive;
    history.reflectionResolveActive = screenSpace.externalReflectionResolvePlanned;
    history.screenReflectionActive = screenReflectionActive;
    history.frameStamp = frameStamp;
    history.valid = true;
    if (view.advancedGraphicsSnapshotValid) {
        view.advancedGraphicsSnapshot.taaFeedback = view.taa.valid ? taa.feedback : 0;
        resources.Update(view.advancedGraphicsCB, &view.advancedGraphicsSnapshot, sizeof(AdvancedGraphicsCB));
    }
}

void PrepareViewPassContext(RenderViewInputs& context, RenderViewResources& view)
{
    // ビューの大きさやカメラの向き、出力先などを、描画パスが見る共有の状態 (RenderViewInputs) へ書く。TAA のジッターもここで決める。
    const auto& camera = context.camera;
    context.cullProjScaleY = camera.GetProjectionMatrix().m[1][1];
    context.cullOrthographic = IsOrthographicProjection(camera.m_projection);
    context.cullCameraForward = camera.GetForward();
    // ライトの転送とカスタムポストの抽出は、パイプラインの組み立てよりも先にこのビューの資源を読む。
    context.viewResources = &view;
    context.width = view.width;
    context.height = view.height;
    context.outputWidth = view.nativeWidth;
    context.outputHeight = view.nativeHeight;
    context.chainOutputRT = (view.needsUpscale && view.upscaleSrc.IsValid()) ? view.upscaleSrc : context.outputRT;
    context.environmentResources = &context.resources.Lifetime().AcquireOwnedSystem<SkyResources>().environmentResources;
    context.froxelFogState = &view.froxelState;
    PrepareViewJitter(context, view);
}

void PrepareViewLighting(RenderViewInputs& context, RenderViewResources& view,
    RenderLightingInput&& lighting, const PreparedShadows& shadows, uint64_t frame)
{
    // ビューのライティングの入力 (ライト・影) を共有の状態へ設定し、静的な影のキャッシュと、点光源の準備を行う。
    lighting.lightVP = shadows.lightVP;
    lighting.lightView = shadows.lightView;
    lighting.lightEyePos = shadows.lightPos;
    lighting.shadowBiasNDC = shadows.cascades[0].biasNDC;
    lighting.shadowCascadeCount = shadows.count;
    std::copy_n(shadows.cascades, shadows.count, lighting.shadowCascades);
    context.Lighting() = std::move(lighting);
    PrepareViewPunctualShadowCache(context, view);
    PrepareViewPunctualLighting(context, view.renderPlan, frame);
}

PunctualShadowTileHistory* ViewPunctualShadowHistory(RenderViewResources& view)
{
    // 点光源の影のタイル履歴を返す。計測用の環境変数が legacy のときは、使わないので nullptr を返す。
    // 比較計測の legacy 設定では固定タイル履歴を提供しない。
    // 環境変数 FBZZ_PUNCTUAL_SHADOW_TILE_MODE が legacy のときだけ旧方式にする。比較計測用で、起動後に最初の 1 回だけ読む。
    static const bool useStableTiles = [] {
        const char* mode = std::getenv("FBZZ_PUNCTUAL_SHADOW_TILE_MODE");
        return !mode || std::string_view{mode} != "legacy";
    }();
    return useStableTiles ? &view.punctualShadowTiles : nullptr;
}

void CommitViewRenderState(const RenderPassOutputs& out, RenderViewResources& view, bool graphExecuted)
{
    // 描画の結果を、次のフレームへ引き継ぐ。静的な影のキャッシュの状態を保存する。
    // TAA のピンポン向きと露出のリセット世代は、各パスが RenderViewResources へ直接書くので、ここでは扱わない。
    // graphExecuted が false (描画グラフが実行されなかった) のときは、影のキャッシュを使えない状態にする。
    if (view.staticPunctualShadowAtlas.IsValid()) {
        view.staticPunctualShadowReady = graphExecuted ? out.staticPunctualShadowCache.publishedTileMask : 0;
        view.staticPunctualShadowKeys = out.staticPunctualShadowCache.contentKeys;
    }
    if (view.staticShadowAtlas.IsValid()) {
        for (int index = 0; index < kMaxShadowCascades; ++index) {
            view.shadowCascadeCaches[index].valid = graphExecuted && (out.staticShadowCache.readyMask & (1u << index));
            view.shadowCascadeCaches[index].contentKey = out.staticShadowCache.contentKeys[index];
        }
    }
}
}
