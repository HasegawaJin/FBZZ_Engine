/// @file    ViewPreparation.cpp
/// @brief   カスケードのフィッティングとビュー別 GPU 定数の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-09-21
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
/// キャッシュして使い回す遠景カスケードの範囲を広げる割合 (12.5%)。使い回している間にカメラが少し動いても、影の範囲から外れないための余白。
constexpr float CACHED_SHADOW_PADDING = 0.125f;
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
/// @note 視錐台スライス [nearZ, farZ] の外接球。centerDistance はカメラ前方への距離。
/// @note 8 頂点へ合わせるとカメラの回転で箱の大きさが変わり、影の精細度が脈動する。
/// @note 外接球の半径は向きに依存しない。
struct FrustumSliceSphere {
    float centerDistance = 0.0f;  ///< スライス球の中心までの距離。
    float radius         = 0.0f;  ///< スライス球の半径。
};

FrustumSliceSphere ComputeFrustumSliceSphere(const renderer::Camera& camera,
                                             float nearZ, float farZ)
{
    // 視錐台の一部 (nearZ〜farZ の区間) を包む球 (中心までの距離と半径) を求める。カスケードシャドウの範囲を決めるのに使う。
    // 球を使うのは、カメラが回っても球の大きさが変わらないため。箱を使うと回転で影の細かさが脈動する。
    // 度からラジアンへの変換係数 (円周率 / 180)。
    constexpr float DEG_TO_RAD = 0.01745329251994329577f;
    nearZ = (std::max)(nearZ, 0.01f);
    farZ  = (std::max)(farZ, nearZ + 0.01f);

    // 平行投影は錐台ではなく直方体なので、対角の傾きという概念が無い。
    // スライスの外接球は「中央 + 半対角」でそのまま求まる。
    // 正射影の場合は、区間の直方体の中心と、中心から角までの距離 (半対角) で求まる。
    if (IsOrthographicProjection(camera.m_projection)) {
        const float halfH = (std::max)(camera.m_orthoHeight, 0.01f) * 0.5f;
        const float halfW = halfH * camera.m_aspect;
        const float halfD = (farZ - nearZ) * 0.5f;
        FrustumSliceSphere box;
        box.centerDistance = (nearZ + farZ) * 0.5f;
        box.radius = std::sqrt(halfW * halfW + halfH * halfH + halfD * halfD);
        return box;
    }

    // 視錐台の対角方向の傾き。k = |(±aspect*t, ±t, 1)| の xy 成分の長さ。
    // 透視投影の場合、視野角から視錐台の対角方向の広がり k を求め、球の中心と半径を式で出す。
    const float tanHalfFov = std::tan(camera.m_fovY * 0.5f * DEG_TO_RAD);
    const float k  = tanHalfFov * std::sqrt(1.0f + camera.m_aspect * camera.m_aspect);
    const float k2 = k * k;

    FrustumSliceSphere sphere;
    // near 面が far 面より広いほど中心は手前へ寄る。k² が十分大きいときは
    // far 面の外接円がスライス全体を包むので、中心は far 面上に載る。
    if (k2 >= (farZ - nearZ) / (farZ + nearZ)) {
        sphere.centerDistance = farZ;
        sphere.radius         = farZ * k;
        return sphere;
    }

    const float sum  = farZ + nearZ;
    const float diff = farZ - nearZ;
    sphere.centerDistance = 0.5f * sum * (1.0f + k2);
    sphere.radius = 0.5f * std::sqrt(diff * diff
                                   + 2.0f * (farZ * farZ + nearZ * nearZ) * k2
                                   + sum * sum * k2 * k2);
    return sphere;
}

/// @note practical split scheme。対数分割 (手前を細かく) と等分割 (遠方を細かく) を lambda で補間する。
/// @note 対数だけだと遠景の影が溶け、等分だけだと足元が粗くなる。
/// @note outSplits[i] は「カスケード i が担当する far 距離」。outSplits[count-1] == shadowDistance。
void ComputeCascadeSplits(float nearZ, float shadowDistance, int cascadeCount,
                          float lambda, float* outSplits)
{
    // カスケードの境目の距離を求める。手前を細かくする対数分割と、均等な分割を、lambda (0〜1) で混ぜる実用的な方式 (practical split scheme)。
    // 結果は outSplits に書く。
    // lambda を 0〜1 に収め、各カスケードについて、対数分割と均等分割の値を混ぜた境目を計算する。
    const float clampedLambda = std::clamp(lambda, 0.0f, 1.0f);
    const float range         = shadowDistance - nearZ;

    // カスケードを 1 つずつ作る。担当する区間の球を求め、範囲を決め、ライトから見た正射影行列を作る。
    for (int i = 0; i < cascadeCount; ++i) {
        const float ratio = static_cast<float>(i + 1) / static_cast<float>(cascadeCount);
        const float logSplit     = nearZ * std::pow(shadowDistance / nearZ, ratio);
        const float uniformSplit = nearZ + range * ratio;
        outSplits[i] = clampedLambda * logSplit + (1.0f - clampedLambda) * uniformSplit;
    }
    // 丸め誤差で最遠が shadowDistance を下回ると、影の到達距離が設定より短くなる。
    outSplits[cascadeCount - 1] = shadowDistance;
}
}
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

const char* ObjectMaskDisabledReason(const RenderViewResources& view,
    ResourceManager& resources, const RenderSettings& settings, uint64_t frame)
{
    // 物体マスク (特定の物体だけを別の画像に描く仕組み) が使えない理由を文字列で返す。使えるなら nullptr。
    // 資源が作れていない、シェーダーが読めない、有効な要求が届いていない、のどれかをログで見分けるために使う。
    if (!view.objectMask.IsValid()) {
        return "objectMaskRT is not created.";
    }
    if (!OwnedHandle(resources, &OutlineMaskResources::selectionMaskPso).IsValid()) {
        return "selectionMaskPso is not created.";
    }
    if (!OwnedHandle(resources, &OutlineMaskResources::objectMaskShader).IsValid()
        && !OwnedHandle(resources, &OutlineMaskResources::objectMaskSkinnedShader).IsValid()) {
        return "Neither of the Pipeline/Mask shaders could be loaded.";
    }
    if (settings.objectMaskRequests.empty()) {
        return "No requests have arrived (a different RenderSettings instance?).";
    }
    for (const auto& request : settings.objectMaskRequests) {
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
    context.ssaoEnabled = screenSpaceReady && settings.postProcess.ambientOcclusion.enabled
        && OwnedHandle(resources, &PostProcessResources::ssaoShader).IsValid()
        && OwnedHandle(resources, &PostProcessResources::ssaoBlurShader).IsValid()
        && view.ssaoRaw.IsValid() && view.ssaoBlur.IsValid();
    context.selectionOutlineEnabled = settings.showSelectionOutline
        && (!settings.selectedObjects.empty() || previewSelection) && view.selectionMask.IsValid()
        && OwnedHandle(resources, &OutlineMaskResources::selectionMaskPso).IsValid()
        && OwnedHandle(resources, &OutlineMaskResources::selectionOutlineShader).IsValid();

    ScreenSpaceViewEffects effects;
    effects.objectMaskDisabledReason = ObjectMaskDisabledReason(view, resources, settings, frame);
    context.objectMaskEnabled = effects.objectMaskDisabledReason == nullptr;
    // AO は GTAO が使えれば GTAO を優先し、無ければ SSAO を使う。
    if (screenSpaceReady && settings.IsGtaoActive() && view.gtaoBlur.IsValid()) {
        context.screenAoTexture = view.gtaoBlur;
        effects.ambientOcclusionStrength = 1.0f;
    } else if (context.ssaoEnabled) {
        context.screenAoTexture = view.ssaoBlur;
        effects.ambientOcclusionStrength = settings.postProcess.ambientOcclusion.intensity;
    }
    if (screenSpaceReady && settings.contactShadow.enabled && view.contactShadowResult.IsValid()) {
        context.screenContactShadowTexture = view.contactShadowResult;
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
    const bool useCache = context.info.GetCapabilities().depthRegionClear && context.settings.geometryDrawMode != GeometryDrawMode::MESH_SHADER && std::any_of(shadows.begin(), shadows.end(), [](const auto& shadow) { return shadow.cacheStaticDepth; });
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

    const auto& handles = context.handles;
    const bool buffersReady = handles.punctualLightBuffer.IsValid() && handles.clusterCB.IsValid();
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
        resources.Update(handles.punctualLightBuffer, lights.data(), lights.size() * sizeof(PunctualLightGPU));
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
    resources.Update(handles.clusterCB, &constants, sizeof(constants));

    // 反射や捕捉の別視点には、メインカメラのクラスタ割り当てを使わず全数を走査する。
    // 反射やプローブの撮影のような別の視点では、メインカメラ用のクラスター割り当てが合わないので、全部のライトを順に走査する設定を別に作って渡す。
    ClusterConstantsCB linearConstants = constants;
    linearConstants.clusterLightMode = static_cast<uint32_t>(
        mode == ClusterLightMode::Legacy ? ClusterLightMode::Legacy : ClusterLightMode::Linear);
    linearConstants.clusterDebugMode = 0u;
    linearConstants.manyLightControl = 0u;
    resources.Update(handles.clusterLinearCB, &linearConstants, sizeof(linearConstants));
}

namespace {
/// アトラス (複数の影を 1 枚のテクスチャに並べたもの) の配置。1 分割なら全面、2 分割以上なら 2x2 タイル。
struct ShadowAtlasLayout {
    uint32_t atlasResolution = 1;  ///< アトラス全体の 1 辺の画素数。
    uint32_t tilesPerSide = 1;     ///< 1 辺に並べるタイルの数。
    uint32_t tileSize = 1;         ///< タイル 1 枚の 1 辺の画素数。
};

/// 1 つのカスケードの球と、1 画素が覆うワールド距離。
struct CascadeFit {
    math::Vector3 center;      ///< 球の中心 (テクセルスナップ後)。
    float radius = 0.0f;       ///< 球の半径。
    float texelWorldSize = 0.0f;  ///< 影テクスチャの 1 画素のワールドでの大きさ。
};

/// ライトの向きから決まる、カスケード共通の座標系。
struct CascadeLightFrame {
    math::Vector3 direction;  ///< 光の向き。
    math::Vector3 up;         ///< 光から見たときの上方向。
    math::Matrix4 snapView;   ///< 位置を持たない回転だけのライト空間。テクセルスナップの量子化格子として使う。
    math::Matrix4 snapViewInv; ///< snapView の逆行列。
};

/// カスケードの数に応じて、アトラスのタイルの配置を決める。
/// 1 枚に収めれば影を読む 20 以上のシェーダーがバインドもサンプラーも変えずに済む。解像度とメモリは分割数によらず一定で、変わるのは面積の配分だけ。
ShadowAtlasLayout MakeShadowAtlasLayout(const RenderSettings& settings, int cascadeCount)
{
    ShadowAtlasLayout layout;
    layout.atlasResolution = (std::max)(settings.shadow.mapResolution, 1u);
    layout.tilesPerSide    = (cascadeCount > 1) ? 2u : 1u;
    layout.tileSize        = (std::max)(layout.atlasResolution / layout.tilesPerSide, 1u);
    return layout;
}

/// ライトの向きから、カスケード共通の座標系を作る。光が真上・真下に近いと通常の上方向と平行になるので、そのときだけ別の軸を使う。
CascadeLightFrame MakeCascadeLightFrame(const math::Vector3& lightDirection)
{
    CascadeLightFrame frame;
    frame.direction = lightDirection;
    frame.up = (std::abs(lightDirection.y) > 0.99f) ? math::Vector3{ 1.0f, 0.0f, 0.0f } : math::Vector3{ 0.0f, 1.0f, 0.0f };
    frame.snapView = math::Matrix4::LookAt(math::Vector3::ZERO, lightDirection, frame.up);
    frame.snapViewInv = math::Matrix4::Inverse(frame.snapView);
    return frame;
}

/// 視錐台スライスの外接球を、シーン全体の球 (bounds) の中に収め、テクセルスナップして、カスケードの球を決める。
/// pad が真なら、キャッシュして使い回す遠景のカスケードとして範囲に余白を足す。
CascadeFit FitCascade(const Camera& camera, const ShadowBounds& bounds, const FrustumSliceSphere& slice,
    const CascadeLightFrame& light, uint32_t tileSize, bool pad)
{
    // シーン全体より大きい影ボリュームを作っても無駄なテクセルが増えるだけ。
    CascadeFit fit;
    fit.radius = (std::max)((std::min)(slice.radius, bounds.radius), 1.0f);
    math::Vector3 center = camera.m_position + camera.GetForward() * slice.centerDistance;
    if (fit.radius < bounds.radius) {
        // シーン球からはみ出さないよう、中心をシーン球内へ引き戻す。
        const math::Vector3 offset   = center - bounds.center;
        const float         distance = offset.Length();
        const float         limit    = (std::max)(bounds.radius - fit.radius, 0.0f);
        if (distance > limit && distance > 0.0001f) {
            center = bounds.center + offset * (limit / distance);
        }
    } else {
        center = bounds.center;
    }
    if (pad) {
        fit.radius *= 1.0f + CACHED_SHADOW_PADDING;
    }
    // テクセルスナップ。中心がカメラに追従するとサブテクセルのずれで輪郭が波打つ
    // (shadow swimming)。ライト空間で 1 テクセル単位へ量子化すると標本位置が固定される。
    fit.texelWorldSize = (fit.radius * 2.0f) / static_cast<float>(tileSize);
    math::Vector4 lightSpace = light.snapView * math::Vector4{ center.x, center.y, center.z, 1.0f };
    lightSpace.x = std::floor(lightSpace.x / fit.texelWorldSize) * fit.texelWorldSize;
    lightSpace.y = std::floor(lightSpace.y / fit.texelWorldSize) * fit.texelWorldSize;
    const math::Vector4 snapped = light.snapViewInv * lightSpace;
    fit.center = { snapped.x, snapped.y, snapped.z };
    return fit;
}

/// カスケードの球から、ビュー・射影、視錐台、1 画素の大きさ、分割の遠端、バイアス (自己影を避ける補正) を作る。
ShadowCascade BuildCascade(const CascadeFit& fit, const CascadeLightFrame& light, float sceneRadius, float shadowBias,
    float sliceFar)
{
    // 深度レンジ。ボリュームの外にいる背の高い caster も影を落とせるよう、
    // ライト方向の引きはシーン全体の広がりから取る (near/far を広げても塗る面積は増えない)。
    const float radius     = fit.radius;
    const float pullback   = (std::max)(sceneRadius, radius) + 20.0f;
    const float depthRange = pullback + radius + 20.0f;
    const math::Vector3 eye  = fit.center - light.direction * pullback;
    const math::Matrix4 view = math::Matrix4::LookAt(eye, fit.center, light.up);
    const math::Matrix4 proj = math::Matrix4::Orthographic(-radius, radius, -radius, radius, 1.0f, depthRange);
    ShadowCascade cascade;
    cascade.viewProjection = proj * view;
    cascade.view           = view;
    cascade.eyePos         = eye;
    cascade.frustum        = math::Frustum::FromViewProjection(cascade.viewProjection);
    cascade.texelWorldSize = fit.texelWorldSize;
    cascade.splitFar       = sliceFar;
    // ワールド空間で約 5mm 相当の一定バイアスになるよう深度レンジで正規化する。
    // カスケードごとにレンジが違うので、値もカスケードごとに持つ。
    cascade.biasNDC = (0.005f * shadowBias) / (std::max)(depthRange - 1.0f, 1.0f);
    return cascade;
}

/// アトラス内のタイル位置 (2x2 を左上から Z 字順に埋める) と、アトラス内の UV の矩形を決める。
void AssignAtlasTile(ShadowCascade& cascade, int index, const ShadowAtlasLayout& layout)
{
    const uint32_t tileX = static_cast<uint32_t>(index) % layout.tilesPerSide;
    const uint32_t tileY = static_cast<uint32_t>(index) / layout.tilesPerSide;
    cascade.viewportX    = tileX * layout.tileSize;
    cascade.viewportY    = tileY * layout.tileSize;
    cascade.viewportSize = layout.tileSize;
    const float atlas   = static_cast<float>(layout.atlasResolution);
    const float uvScale = static_cast<float>(layout.tileSize) / atlas;
    cascade.atlasRect = {
        static_cast<float>(cascade.viewportX) / atlas,
        static_cast<float>(cascade.viewportY) / atlas,
        uvScale, uvScale
    };
}
} // namespace

PreparedShadows PrepareShadows(const Camera& camera, const RenderSettings& settings,
    const ShadowBounds& bounds, const math::Vector3& lightDirection, const ShadowFit& fit)
{
    // カスケードシャドウ (CSM) の領域をすべて計算して返す。
    // 1 枚の影の画像で遠くまで覆うと足元が粗くなるので、視錐台を距離で区切り、手前ほど狭い範囲に 1 枚ずつ割り当てて、足元の精細さを保つ。
    // 結果: 各カスケードのビュー・射影行列、アトラス内の位置、1 画素の大きさ、バイアスなど。
    // 精細さを決めるのは解像度ではなく「1 テクセルが覆うワールド距離」。単一マップでは
    // 到達距離を伸ばすと分母が伸びるだけで、近距離の精細さと両立しない。
    // shadowBounds (シーン全体) は「これ以上大きくしない」上限としてだけ使う。
    PreparedShadows result;
    const int cascadeCount = std::clamp(settings.shadow.cascadeCount, 1, fbzz::renderer::kMaxShadowCascades);
    result.count = cascadeCount;
    const ShadowAtlasLayout layout = MakeShadowAtlasLayout(settings, cascadeCount);

    // 影が届く最大距離。ライトに手動の指定があればそれを、無ければ設定の自動値を使う。
    const float shadowDistance = (fit.distance > 0.0f)
        ? (std::max)(fit.distance, 1.0f)
        : (std::max)(settings.shadow.autoFitDistance, 1.0f);
    float cascadeSplits[fbzz::renderer::kMaxShadowCascades] = {};
    // カスケードの境目の距離を求める。
    ComputeCascadeSplits((std::max)(camera.m_near, 0.01f), shadowDistance,
                         cascadeCount, settings.shadow.cascadeSplitLambda, cascadeSplits);
    const CascadeLightFrame light = MakeCascadeLightFrame(lightDirection);

    auto& cascades = result.cascades;
    float cascadeSliceNear = (std::max)(camera.m_near, 0.01f);
    for (int i = 0; i < cascadeCount; ++i) {
        const float sliceFar = cascadeSplits[i];
        // このカスケードが担当する視錐台スライスの外接球 (向きに依存しないので回転で脈動しない)。
        const FrustumSliceSphere slice = ComputeFrustumSliceSphere(camera, cascadeSliceNear, sliceFar);
        const bool pad = fit.padCachedCascades && i >= std::min(2, cascadeCount - 1);
        const CascadeFit cascadeFit = FitCascade(camera, bounds, slice, light, layout.tileSize, pad);
        cascades[i] = BuildCascade(cascadeFit, light, bounds.radius, fit.bias, sliceFar);
        AssignAtlasTile(cascades[i], i, layout);
        cascadeSliceNear = sliceFar;
    }

    // 単一のライト行列で足りるパス (パーティクル自己影など) 向けの代表値。
    // 到達範囲を最も広く覆う最遠カスケードを渡す。ビルボードの正対に view の内訳が要るので、
    // view と viewProjection は必ず同じカスケードから対で渡す。
    const ShadowCascade& widestCascade = cascades[cascadeCount - 1];
    result.lightVP = widestCascade.viewProjection;
    result.lightView = widestCascade.view;
    result.lightPos = widestCascade.eyePos;
    return result;
}

/// @see https://www.cryengine.com/docs/static/engines/cryengine-3/categories/1114113/pages/21267738 Cached Shadows: Placement and Update。
bool PrepareShadowCascadeCache(ShadowCascadeCache& cache, PreparedShadows& shadows,
    const Camera& camera, const math::Vector3& lightDirection, const FarShadowCacheKey& key, const CascadeSlot& slot)
{
    const auto [frame, index] = slot;
    // 遠景のカスケードを前フレームの結果で使い回せるかを判定する。
    // 条件: キーが同じ、次のフレームである、更新の周期 (遠いほど長い) に達していない、カメラとライトの向きの変化が小さい、位置のずれが余白に収まる、など。
    // 使い回せるなら、前のカスケードの内容へ差し替えて true を返し、そうでなければ今回のカスケードを新しい基準として保存する。
    constexpr float MIN_CAMERA_FORWARD_DOT = 0.966f;
    constexpr float MIN_LIGHT_DIRECTION_DOT = 0.9999905f;
    if (index <= 0 || index >= shadows.count) {
        return false;
    }
    const bool farthest = index == shadows.count - 1;
    const uint64_t interval = farthest ? 8u : 4u;
    const uint64_t phase = farthest ? 0u : 2u;
    auto& cascade = shadows.cascades[index];
    const float precedingSplit = shadows.cascades[index - 1].splitFar;
    const auto cameraForward = camera.GetForward();
    const float radius = cache.cascade.texelWorldSize * static_cast<float>(cache.cascade.viewportSize) * 0.5f;
    // 投影の余白を一部残し、テクセル丸めとライトの微小回転でも受光範囲が端から外れないようにする。
    const float translationLimit = radius * CACHED_SHADOW_PADDING * 0.5f;
    const bool reuse = cache.valid && cache.key == key && frame == cache.previousFrame + 1
        && frame % interval != phase && frame - cache.updateFrame < interval && cache.precedingSplit == precedingSplit
        && cache.cascade.splitFar == cascade.splitFar && cache.cascade.viewportSize == cascade.viewportSize
        && cache.cascade.viewportX == cascade.viewportX && cache.cascade.viewportY == cascade.viewportY
        && std::abs(cache.cascade.texelWorldSize - cascade.texelWorldSize) <= cache.cascade.texelWorldSize * 0.01f
        && std::abs(cache.cascade.biasNDC - cascade.biasNDC) <= std::abs(cache.cascade.biasNDC) * 0.01f
        && math::Vector3::Dot(cache.cameraForward, cameraForward) >= MIN_CAMERA_FORWARD_DOT
        && math::Vector3::Dot(cache.lightDirection, lightDirection) >= MIN_LIGHT_DIRECTION_DOT
        && (std::abs(cache.lightDirection.y) > 0.99f) == (std::abs(lightDirection.y) > 0.99f)
        && (cascade.eyePos - cache.cascade.eyePos).Length() <= translationLimit;

    cache.previousFrame = frame;
    if (reuse) {
        cascade = cache.cascade;
        if (farthest) {
            shadows.lightVP = cascade.viewProjection;
            shadows.lightView = cascade.view;
            shadows.lightPos = cascade.eyePos;
        }
    } else {
        cache.valid = false;
        cache.cascade = cascade;
        cache.key = key;
        cache.cameraForward = cameraForward;
        cache.lightDirection = lightDirection;
        cache.updateFrame = frame;
        cache.precedingSplit = precedingSplit;
    }
    return reuse;
}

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
    agData.lutBlend              = (rs.lutColorGrading.enabled && passCtx.resources.Get(passCtx.handles.proceduralColorLut) != nullptr)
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
        passHandles.iblIrradiance.IsValid() && passHandles.iblPrefilter.IsValid();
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

void PrepareTaaProviderHistory(const RenderViewInputs& context, RenderViewResources& view)
{
    // TAA の履歴が、前フレームから連続しているかを判定する。連続していなければ (描画方式・反射の有無・フレーム番号が飛んだ等) 履歴を捨てて、世代 (epoch) を進める。
    // 履歴を使う前に呼ばれる。連続していれば TAA の feedback (履歴をどれだけ混ぜるか) を設定に合わせて GPU へ書く。
    auto& history = view.taa.provider;
    // レイ反射と SSR の寄与は前段のパスの実行結果。TAA はそれらの後に走るので、ブラックボードから読む。
    const bool rayReflectionActive = context.Res().Blackboard(bbkey::RAY_REFLECTION_DISPATCHED);
    const bool screenReflectionActive = context.Res().Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
    const bool changed = !history.valid || history.mode != view.renderPlan.effectiveMode
        || history.reflectionActive != rayReflectionActive
        || history.reflectionResolveActive != context.externalReflectionResolvePlanned
        || history.screenReflectionActive != screenReflectionActive
        || context.frameStamp <= history.frameStamp || context.frameStamp - history.frameStamp != 1;
    if (changed) {
        view.taa.valid = false;
        ++history.epoch;
    }
    history.mode = view.renderPlan.effectiveMode;
    history.reflectionActive = rayReflectionActive;
    history.reflectionResolveActive = context.externalReflectionResolvePlanned;
    history.screenReflectionActive = screenReflectionActive;
    history.frameStamp = context.frameStamp;
    history.valid = true;
    if (view.advancedGraphicsSnapshotValid) {
        view.advancedGraphicsSnapshot.taaFeedback = view.taa.valid ? context.settings.taa.feedback : 0;
        context.resources.Update(view.advancedGraphicsCB, &view.advancedGraphicsSnapshot, sizeof(AdvancedGraphicsCB));
    }
}

void PrepareViewPassContext(RenderViewInputs& context, RenderViewResources& view)
{
    // ビューの大きさやカメラの向き、出力先などを、描画パスが見る共有の状態 (RenderViewInputs) へ書く。TAA のジッターもここで決める。
    const auto& camera = context.camera;
    context.cullProjScaleY = camera.GetProjectionMatrix().m[1][1];
    context.cullOrthographic = IsOrthographicProjection(camera.m_projection);
    context.cullCameraForward = camera.GetForward();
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

void CommitViewRenderState(const RenderViewInputs& context, const RenderPassOutputs& out, RenderViewResources& view, bool graphExecuted)
{
    // 描画の結果を、次のフレームへ引き継ぐ。静的な影のキャッシュの状態、TAA のピンポン向き、露出のリセット世代を保存する。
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

    // 今回の TAA 履歴と露出リセット世代を次のフレームへ引き継ぐ。
    view.taa.flip = context.handles.taaFlip;
    view.exposureResetGeneration = context.handles.exposureResetGeneration;
}
}
