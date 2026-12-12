/// @file    PathTracingPipeline.cpp
/// @brief   Reference Path の被覆判定・Progressive 資源準備・専用ビュー構成 (Game プロファイルの資源は PathGameResources.cpp)。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/Features/RayTracing/PathTracing/PathTracingPipeline.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/RayTracing/Passes/RayPathTracePass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayGameReconstructionPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Graphics/Features/RayTracing/RayDebugPipeline.hpp>
#include <Graphics/Features/RayTracing/RayViewParts.hpp>
#include "../../PostProcess/PostProcessGraphPasses.hpp"
#include "../Passes/RayPathOutputPasses.hpp"
#include "../RayGraphDeclarations.hpp"
#include <algorithm>
#include <bit>
#include <limits>

#include "PathTracingInternal.hpp"

namespace fbzz::renderer {

using path_tracing_detail::PrepareGameResources;

namespace {


/// シーンの光源・Punctual・クッキー・雲影が Path で扱える状態かを返す。
/// @param[in] lighting このフレームの照明の入力。
/// @param[in] useSceneLights シーンの光源をレイの光源表で扱えるか。扱えなければ Punctual とクッキーがあると被覆できない。
/// @return 扱えるなら true。
bool IsPathSceneLightingSupported(const RenderLightingInput& lighting, bool useSceneLights)
{
    const auto& light = lighting.lightData;
    return (useSceneLights || (lighting.punctualLights.empty()
            && light.pointLightCount == 0 && light.spotLightCount == 0 && lighting.legacyShapedLightCount == 0))
        && (useSceneLights || lighting.lightCookieViewCount == 0) && lighting.cloudShadowStrength == 0.0f;
}

/// 空・雲・太陽月・水中・コースティクスが Path の環境として扱える状態かを返す。
bool IsPathSkyEnvironmentSupported(const RenderEnvironmentInput& environment, bool blackSky)
{
    return (!environment.sky || blackSky) && !environment.cloudEnabled
        && (!environment.sunMoon || ((!environment.sunMoon->sunEnabled || environment.sunMoon->sunDiskIntensity == 0.0f)
            && (!environment.sunMoon->moonEnabled || environment.sunMoon->moonBrightness == 0.0f)
            && environment.sunMoon->starBrightness <= 0.0f))
        && !environment.underwater.enabled && !environment.caustics.enabled;
}

/// Path の光源・環境の入力を組み立て、照明と設定が Path で描ける範囲か (supported) を決める。
/// @param[in] parts 効果の計画が読む部品 (照明と環境の入力・カメラの背景色・天候・IBL と霧と体積光の設定)。
/// @return パスシーンの構築に渡す照明。
RayPathLighting MakePathLighting(const RayViewParts& parts)
{
    const auto& frame = parts.core.PassInputs();
    const auto& camera = parts.core.GetCamera();
    RayPathLighting result;
    const auto& light = frame.Lighting().lightData;
    result.direction = light.lightDir;
    // 既存ライトは Lambert の 1/pi を省いた強度なので、放射輝度契約へ一度だけ変換する。
    result.directionalRadiance = light.lightColor * (light.lightIntensity * math::PI);
    result.environmentRadiance = {camera.m_backgroundColor.x,
        camera.m_backgroundColor.y, camera.m_backgroundColor.z};
    result.useSceneLights = RayLightingOf(frame.Lighting()).complete;
    result.lights = RayLightingOf(frame.Lighting()).lights;
    if (result.useSceneLights) {
        result.direction = {0, -1, 0};
        result.directionalRadiance = {};
    }
    const auto& environment = frame.Environment();
    const auto& raw = RayEnvironmentOf(environment);
    if (raw.requested && raw.pixels) {
        result.environmentContentVersion = raw.pixels->contentVersion;
        result.environmentRotation = raw.rotationRadians;
        result.environmentIntensity = raw.intensity;
    }
    const bool blackSky = environment.sky && environment.sky->skyScatterIntensity == 0.0f;
    if (blackSky) {
        result.environmentRadiance = {};
    }
    result.supported = !parts.environment.weatherAltersSurfaces
        && IsPathSceneLightingSupported(frame.Lighting(), result.useSceneLights)
        && IsPathSkyEnvironmentSupported(environment, blackSky)
        && (!parts.ibl.enabled || raw.requested) && (!raw.requested || raw.ready)
        && !parts.postProcess.fog.enabled
        && !parts.froxelFog.enabled && !parts.volumetricLight.enabled;
    return result;
}

bool IsPathTextureReady(ResourceManager& resources, ResourceHandle<TextureTag> handle)
{
    const auto* texture = resources.Get(handle);
    return texture && texture->GetBindlessIndex() != INVALID_BINDLESS_INDEX
        && texture->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
}

/// このビューがパストレースを要求し、必要な機能と描画入力が揃っているかを返す。
bool IsPathViewRequested(const RayViewParts& parts)
{
    const auto& request = parts.modeRequest;
    const auto& frame = parts.core.PassInputs();
    const auto& layout = parts.core.Layout();
    const auto capabilities = parts.core.Info().GetCapabilities();
    return frame.experimentalFeaturesEnabled && request.mode == RenderMode::PATH_TRACING
        && capabilities.inlineRayQuery && capabilities.bindless && frame.renderInputs
        && layout.width && layout.height;
}

/// インスタンスが Path の被覆条件 (頂点形式・片面・LOD、Game では材質・ルート) を満たすかを返す。
/// @param[in] source レイシーンを集めた元の描画入力。インスタンスの元の描画項目とオブジェクトを引く。
/// @param[in] scene Path の対象集合。インスタンスの形状キーを引く。
/// @param[in] instance 調べるインスタンス。
/// @param[in] gameProfile Game プロファイルか。Game は Raster の一次可視と揃える材質の条件を足す。
/// @return 被覆できれば true。
bool IsPathInstanceCoverable(const RenderInputs& source, const RayScene& scene, const RaySceneInstance& instance,
    bool gameProfile)
{
    const auto& key = scene.geometries[instance.geometryIndex].key;
    const auto& item = source.items[instance.sourceItem];
    const auto& object = source.Objects()[item.Geometry().objectIndex];
    if (key.vertexStride != sizeof(Vertex) || key.positionOffset != offsetof(Vertex, position)
        || instance.doubleSided || object.lodSelectionCameraIndependent) {
        return false;
    }
    // テクスチャなしの定数 alpha=1 は cutoff 未満でなければ全被覆。無作用の clip 閾値も Raster primary と一致する。
    if (gameProfile && (!instance.surface.standardSurfaceSupported || instance.surface.textureMask != 0
        || RayMaterialOf(item.material).capabilities.opacity != RayOpacity::OPAQUE_SURFACE
        || instance.surface.alphaCutoff > instance.surface.baseColor.w || instance.surface.baseColor.w != 1
        || !object.lodVisible || object.lodDither != 0
        || ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer)) {
        return false;
    }
    return true;
}

/// Path に必要なパスが、パスの上書き設定で無効にされていないかを返す。
/// @param[in] graph パス単位の上書き。
/// @param[in] gameProfile Game プロファイルか。Game は GBuffer と再構成のパスも要る。
/// @return すべて有効なら true。
bool ArePathPassesEnabled(const RenderGraphSettings& graph, bool gameProfile)
{
    for (const auto& override : graph.passOverrides) {
        if (!override.enabled && (override.name == passname::RAY_PATH_TRACE || override.name == passname::RAY_PATH_RESOLVE
            || override.name == passname::RAY_PATH_COLOR || override.name == passname::COMPOSITE
            || (gameProfile && (override.name == passname::DEFERRED_GBUFFER || override.name == passname::RAY_GAME_TEMPORAL
                || override.name == passname::RAY_GAME_SPATIAL)))) {
            return false;
        }
    }
    return true;
}

/// 対象集合が Path の被覆条件を満たすかを返す。
/// @param[in] parts 効果の計画が読む部品 (表示モード・カメラの背景の塗り方・シーン入力・パスの上書き)。
/// @param[in] state Path のビュー別資源。対象集合とパスシーンを読む。
/// @return 被覆できれば true。
bool IsPathSceneCovered(const RayViewParts& parts, const RayPathViewResources& state)
{
    const bool covered = state.pathScene.coverageComplete && !parts.plan.IsUnlit()
        && !parts.plan.IsWireframe() && !IsRayDebugView(parts.plan.viewMode)
        && parts.core.GetCamera().m_clearMode == CameraClearMode::SolidColor;
    if (!covered) {
        return false;
    }
    const auto& source = *parts.core.PassInputs().renderInputs;
    for (const auto& instance : state.scene.instances) {
        if (!IsPathInstanceCoverable(source, state.scene, instance, state.gameProfile)) {
            return false;
        }
    }
    if (state.gameProfile) {
        // Raster primary に存在しない analytic light は初期 Game の whole-view fallback。
        for (const auto& emitter : state.pathScene.emitters) {
            if ((emitter.flags & RAY_PATH_EMITTER_VIRTUAL) != 0) {
                return false;
            }
        }
        if (!state.pathScene.shapes.empty()) {
            return false;
        }
    }
    return ArePathPassesEnabled(parts.graph, state.gameProfile);
}

/// Path のシェーダーと resolve 用のパイプラインを読み込み、すべて揃ったかを返す。
/// @param[in,out] resources シェーダー・PSO を読み込む資源の管理器。
/// @param[in] shared 色の転写に使う共通のシェーダーと PSO の持ち主。
/// @param[in,out] rayShared RT の共有状態。Path のシェーダーと PSO を一度だけ読み込んで持つ。
/// @return すべて使えるなら true。
bool PreparePathShaders(ResourceManager& resources, const CommonRenderResources& shared, RayTracingSharedState& rayShared)
{
    if (!resources.Get(rayShared.pathShader)) {
        rayShared.pathShader = resources.Shaders().Load("Assets/Shaders/RayTracing/RayPathTrace.cs.hlsl");
    }
    if (!resources.Get(rayShared.pathResolveShader)) {
        rayShared.pathResolveShader = resources.Shaders().Load("Assets/Shaders/RayTracing/RayPathResolve.hlsl");
    }
    if (!resources.Get(rayShared.pathResolvePSO)) {
        rayShared.pathResolvePSO = resources.Pipelines().Create({RasterizerMode::SOLID_NOCULL, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    }
    return resources.Get(rayShared.pathShader) && resources.Get(rayShared.pathResolveShader)
        && resources.Get(rayShared.pathResolvePSO) && resources.Get(shared.copyColorShader)
        && resources.Get(shared.postprocPSO);
}

/// 解像度が変わったか資源が欠けたときに、Path の出力・履歴・Game 資源を作り直す。
/// @param[in,out] resources 資源の管理器。
/// @param[in] layout ビューの内部解像度。
/// @param[in,out] state Path のビュー別資源。
/// @param[in] pixelCount 画素数。
void EnsurePathStorage(ResourceManager& resources, const RenderViewLayout& layout, RayPathViewResources& state, uint64_t pixelCount)
{
    if (state.width == layout.width && state.height == layout.height && resources.Get(state.output)
        && resources.Get(state.firstSurface) && resources.Get(state.firstMaterial)
        && resources.Get(state.firstGeometry) && resources.Get(state.historyBuffer) && resources.Get(state.idsBuffer)) {
        return;
    }
    resources.Release(state.output);
    resources.Release(state.firstSurface);
    resources.Release(state.firstMaterial);
    resources.Release(state.firstGeometry);
    resources.Release(state.historyBuffer);
    resources.Release(state.idsBuffer);
    resources.Release(state.game.transport);
    resources.Release(state.game.surface);
    for (const auto history : state.game.reconstructionHistory) {
        resources.Release(history);
    }
    resources.Release(state.game.motionInstances);
    resources.Release(state.game.traceConstants);
    resources.Release(state.game.reconstructionConstants);
    state.game = {};
    state.output = resources.RenderTargets().CreateComputeTexture(layout.width, layout.height);
    state.firstSurface = resources.RenderTargets().CreateComputeTexture(layout.width, layout.height);
    state.firstMaterial = resources.RenderTargets().CreateComputeTexture(layout.width, layout.height);
    state.firstGeometry = resources.RenderTargets().CreateComputeTexture(layout.width, layout.height);
    // 初期値は shader が reset 時に全画素へ書く。nullptr によりフレーム内の同期 upload を避ける。
    state.historyBuffer = resources.Buffers().CreateRWStructured(nullptr, static_cast<uint32_t>(pixelCount), sizeof(RayPathHistoryRecord));
    state.idsBuffer = resources.Buffers().CreateRWStructured(nullptr, static_cast<uint32_t>(pixelCount), sizeof(RayPathIdRecord));
    state.width = layout.width;
    state.height = layout.height;
    state.history.Reset();
}

/// 毎フレームのトレースで更新するテクスチャと履歴の書き込み先が使える状態かを返す。
bool ArePathTargetsReady(ResourceManager& resources, const RayPathViewResources& state)
{
    const auto* historyBuffer = resources.Get(state.historyBuffer);
    const auto* idsBuffer = resources.Get(state.idsBuffer);
    if (!IsPathTextureReady(resources, state.output) || !IsPathTextureReady(resources, state.firstSurface)
        || !IsPathTextureReady(resources, state.firstMaterial) || !IsPathTextureReady(resources, state.firstGeometry)) {
        return false;
    }
    if (!resources.Get(state.constants) || !historyBuffer || !idsBuffer) {
        return false;
    }
    return historyBuffer->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX
        && idsBuffer->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
}

/// ライトの表は、シーンに対応するライトがある場合だけシェーダーから読み込めるかを確かめる。
bool AreLightBuffersReady(ResourceManager& resources, const RayPathViewResources& state)
{
    const auto isLightBufferReady = [&](ResourceHandle<StructuredBufferTag> handle) {
        const auto* buffer = resources.Get(handle);
        return buffer && buffer->GetBindlessIndex() != INVALID_BINDLESS_INDEX;
    };
    if (!state.pathScene.emitters.empty() && !isLightBufferReady(state.emitters)) {
        return false;
    }
    if (!state.pathScene.deltaLights.empty() && !isLightBufferReady(state.deltaLights)) {
        return false;
    }
    if (!state.pathScene.shapes.empty() && !isLightBufferReady(state.shapes)) {
        return false;
    }
    return true;
}

/// 環境光をサンプリングするビューでは、先に確保した画像と分布表の読み込み先も必要になる。
bool IsPathEnvironmentReady(ResourceManager& resources, const RayPathViewResources& state,
    const RayEnvironmentInput& environment)
{
    return !(environment.requested && (resources.Get(state.environment)->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || resources.Get(state.environmentTable)->GetBindlessIndex() == INVALID_BINDLESS_INDEX));
}

/// トレース用の定数を埋め、履歴キーで履歴のリセットを決める。
/// @param[in,out] constants 埋める定数。カメラ基底は設定済み。
/// @param[in] parts 効果の計画が読む部品 (資源・カメラ・解像度・動画出力のサンプル数)。
/// @param[in,out] state Path のビュー別資源。履歴を更新する。
/// @param[in] environment 環境の入力。
void FillPathTraceConstants(RayPathTraceConstants& constants, const RayViewParts& parts, RayPathViewResources& state,
    const RayEnvironmentInput& environment)
{
    const auto& layout = parts.core.Layout();
    RayPathIntegratorSettings integrator;
    integrator.maxDistance = (std::numeric_limits<float>::max)();
    // device 再生成 (Reset) は RenderResources が全ビューを解放する。shader hot reload は Manager の版で棄却する。
    const auto key = MakeRayPathHistoryKey(state.pathScene, parts.core.GetCamera(), layout.width, layout.height,
        integrator, {1, parts.core.Resources().Shaders().Version()});
    constants.resetHistory = state.history.Prepare(key) || state.history.GetSampleCount() == 0 ? 1u : 0u;
    constants.width = layout.width;
    constants.height = layout.height;
    constants.instanceCount = state.gpu.instanceCount;
    constants.emitterCount = static_cast<uint32_t>(state.pathScene.emitters.size());
    constants.deltaLightCount = static_cast<uint32_t>(state.pathScene.deltaLights.size());
    constants.shapeLightCount = static_cast<uint32_t>(state.pathScene.shapes.size());
    constants.sampleBase = state.history.GetSampleCount();
    if (!state.gameProfile && parts.plan.sequenceMovieSamplesPerDispatch) {
        constants.samplesPerDispatch = parts.plan.sequenceMovieSamplesPerDispatch;
    }
    constants.maxBounces = integrator.maxBounces;
    constants.rouletteStart = integrator.rouletteStartBounce;
    constants.samplerSeed = integrator.seed;
    const auto& lighting = state.pathScene.lighting;
    constants.lightDirection = {lighting.direction.x, lighting.direction.y, lighting.direction.z, 0};
    constants.lightRadiance = {lighting.directionalRadiance.x, lighting.directionalRadiance.y, lighting.directionalRadiance.z, 0};
    constants.environmentRadiance = {lighting.environmentRadiance.x, lighting.environmentRadiance.y, lighting.environmentRadiance.z, 1};
    constants.environmentMode = environment.requested ? 2u : 1u;
    constants.environmentTableCount = static_cast<uint32_t>(state.environmentDistribution.records.size());
    constants.environmentFaceSize = state.environmentDistribution.faceSize;
    constants.environmentRotation = environment.rotationRadians;
    constants.environmentIntensity = environment.intensity;
}
/// Path の中間テクスチャに共通する資源記述を返す。
RenderGraphResourceDesc MakePathImageDesc(const RenderViewLayout& layout)
{
    RenderGraphResourceDesc image;
    image.kind = RenderGraphResourceKind::Texture;
    image.width = layout.width;
    image.height = layout.height;
    image.transient = false;
    image.allowAliasing = false;
    return image;
}

/// 最終出力とアップスケール元をグラフへ宣言する。
/// @param[in,out] pipeline 宣言先のグラフ。
/// @param[in] core ビューの共通部分 (最終出力先・出力と内部の解像度)。
/// @param[in] view このビューの資源。アップスケール元の描画先を持つ。
/// @param[in] upscale 内部解像度から出力解像度へ拡大するか。
void DeclarePathOutputTargets(RenderPipeline& pipeline, const ViewCore& core, const RenderViewResources& view, bool upscale)
{
    using Kind = RenderGraphResourceKind;
    const auto& layout = core.Layout();
    pipeline.DeclareTarget(resname::OUTPUT, core.OutputRT(),
        {Kind::RenderTarget, layout.outputWidth, layout.outputHeight, Format::RGBA16F, 1, true, true, false});
    if (upscale) {
        pipeline.DeclareTarget(resname::UPSCALE_SRC, view.upscaleSrc,
            {Kind::RenderTarget, layout.width, layout.height, Format::RGBA16F, 1, false, false, false});
    }
}

/// Game の輸送・表面・履歴・モーション表を取り込み資源としてグラフへ宣言する。
void DeclareGamePathRecords(RenderPipeline& pipeline, const RayPathViewResources& state, uint64_t pixelCount)
{
    DeclareImportedRecords(pipeline, resname::RAY_GAME_TRANSPORT, state.game.transport, pixelCount, sizeof(RayGameTransportRecord));
    DeclareImportedRecords(pipeline, resname::RAY_GAME_SURFACE, state.game.surface, pixelCount, sizeof(RayReconstructionSurface));
    DeclareImportedRecords(pipeline, resname::RAY_GAME_HISTORY.Previous(),
        state.game.reconstructionHistory[state.game.historyReadIndex], pixelCount, sizeof(RayReconstructionHistoryRecord));
    DeclareImportedRecords(pipeline, resname::RAY_GAME_HISTORY.Current(),
        state.game.reconstructionHistory[state.game.historyReadIndex ^ 1u], pixelCount, sizeof(RayReconstructionHistoryRecord));
    DeclareImportedRecords(pipeline, resname::RAY_GAME_MOTION_INSTANCES, state.game.motionInstances,
        state.scene.instances.size(), sizeof(RayGameMotionRecord));
}

/// TLAS・ヒット表・読み取りバッファと、材質が読むテクスチャをグラフへ宣言する。
/// @param[in,out] pipeline 宣言先のグラフ。
/// @param[in,out] resources テクスチャの寸法を引く資源の管理器。
/// @param[in] layout ビューの内部解像度。
/// @param[in] state Path のビュー別資源。レイシーンの GPU 公開結果を持つ。
void DeclarePathSceneResources(RenderPipeline& pipeline, ResourceManager& resources, const RenderViewLayout& layout,
    const RayPathViewResources& state)
{
    const auto image = MakePathImageDesc(layout);
    auto& rayScene = resources.Lifetime().AcquireOwnedSystem<RayTracingScene>();
    ImportRayScene(pipeline, rayScene, resources, state.gpu, {resname::RAY_SCENE_TLAS, resname::RAY_HIT_RECORDS,
        resname::RAY_SURFACE_MATERIALS, resname::RAY_READ_BUFFERS});
    for (size_t i = 0; i < state.gpu.readTextures.size(); ++i) {
        const auto* texture = resources.Get(state.gpu.readTextures[i]);
        auto textureDesc = image;
        textureDesc.external = true;
        textureDesc.width = texture ? texture->GetWidth() : 0;
        textureDesc.height = texture ? texture->GetHeight() : 0;
        textureDesc.format = Format::RGBA8;
        pipeline.DeclareTexture(resname::RAY_READ_TEXTURES.At(i), state.gpu.readTextures[i], textureDesc);
    }
}

/// ビューの出力として保持する資源の名前を、Game かどうかで切り替えて設定する。
void SetPathOutputs(RenderPipeline& pipeline, bool gameProfile)
{
    if (gameProfile) {
        pipeline.SetOutputs(resname::OUTPUT, resname::RAY_GAME_TRANSPORT, resname::RAY_GAME_SURFACE, resname::RAY_GAME_HISTORY.Current(), resname::RAY_PATH_MATERIAL, resname::RAY_PATH_GEOMETRY);
    }
    else {
        pipeline.SetOutputs(resname::OUTPUT, resname::RAY_PATH_HISTORY, resname::RAY_PATH_IDS, resname::RAY_PATH_MATERIAL, resname::RAY_PATH_GEOMETRY);
    }
}

}

bool PrepareRayPathView(const RayViewParts& parts, RayTracingScene& rayScene, RenderViewResources& view,
    CommonRenderResources& shared)
{
    // ビューの準備の段で、このビューをパストレースの専用ビューとして描けるかを決め、そのための資源を揃える。
    // 被覆 (シーン・照明・設定が Path で描ける範囲か) を確かめてから、加速構造・シェーダー・出力と履歴を準備する。
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.path;
    auto& resources = parts.core.Resources();
    const auto& layout = parts.core.Layout();
    state.gpu = {};
    state.scene = {};
    state.dispatchSucceeded = false;
    rayView.pathCovered = false;
    rayView.pathPrepared = false;
    const auto& request = parts.modeRequest;
    if (!IsPathViewRequested(parts)) {
        return false;
    }
    RayPathTraceConstants constants;
    state.gameProfile = request.pathProfile == PathTracingProfile::GAME;
    if (!MakeRayPathCameraConstants(parts.core.GetCamera(), constants)) {
        return false;
    }
    const auto& environment = RayEnvironmentOf(parts.core.PassInputs().Environment());
    if (environment.requested && (!environment.ready || !environment.pixels || !resources.Get(environment.rawTexture))) {
        return false;
    }
    if (!RefreshRayEnvironmentTable(resources, environment, state)) {
        return false;
    }

    // 描画を許すレイヤーの物を、中実誘電体も集める規則で集めた対象集合を受け取り (フレーム × 対象集合ごとに 1 回だけ作られる)、
    // 光源表を含むパスシーンを作って被覆を確かめる。
    const auto& source = *parts.core.PassInputs().renderInputs;
    const RaySceneDevice device{parts.core};
    const RaySceneRequest sceneRequest{parts.core.CullingMask(), RaySceneRule::SOLID_DIELECTRICS};
    state.scene = rayScene.FrameScene(device, source, sceneRequest);
    state.pathScene = state.sceneBuilder.Build(state.scene, resources, MakePathLighting(parts));
    if (state.pathScene.emitters.size() > UINT32_MAX || state.pathScene.deltaLights.size() > UINT32_MAX
        || state.pathScene.shapes.size() > UINT32_MAX) {
        return false;
    }
    rayView.pathCovered = IsPathSceneCovered(parts, state);
    if (!rayView.pathCovered) {
        return false;
    }

    // シーン単位の加速構造 (BLAS・TLAS) を準備し、シェーダー・出力・履歴・光源表を揃える。
    state.gpu = rayScene.FrameGpu(device, source, sceneRequest);
    if (!state.gpu.ready) {
        return false;
    }
    if (!PreparePathShaders(resources, shared, rayShared)) {
        return false;
    }
    const uint64_t pixelCount = static_cast<uint64_t>(layout.width) * layout.height;
    if (pixelCount > UINT32_MAX) {
        return false;
    }
    EnsurePathStorage(resources, layout, state, pixelCount);
    if (!resources.Get(state.constants)) {
        state.constants = resources.Buffers().CreateConstant(sizeof(RayPathTraceConstants));
    }
    RefreshRayPathLightBuffers(resources, state);
    if (!ArePathTargetsReady(resources, state) || !AreLightBuffersReady(resources, state)
        || !IsPathEnvironmentReady(resources, state, environment)) {
        return false;
    }
    FillPathTraceConstants(constants, parts, state, environment);
    state.constantsData = constants;
    if (state.gameProfile && !PrepareGameResources(parts.core, view, shared)) {
        return false;
    }
    rayView.pathPrepared = true;
    return true;
}

bool BeginRayPathView(RenderPipeline& pipeline, const RayViewParts& parts, RenderViewLayout& layout,
    RenderScreenSpaceState& screenSpace, RenderViewResources& view, const ViewPipelineExtensions& extensions)
{
    // パストレースが描く専用ビューの始まり。通常経路の効果 (外部の反射・SSR・TAA のジッター) を切り、
    // ホストのパスの登録を始め、チェーンの出力先 (アップスケール元か最終出力) を決めて宣言する。
    pipeline.SetPassOverrides(parts.graph.passOverrides);
    pipeline.SetSchedulePolicy(parts.graph.schedulePolicy);
    screenSpace.specularProvider = SpecularProvider::RASTER;
    layout.dedicatedViewActive = true;
    screenSpace.ssrPassPlanned = false;
    layout.taaJitterNdcX = 0;
    layout.taaJitterNdcY = 0;
    view.taa.valid = false;
    view.taaFrameIndex = 0;
    if (extensions.begin) {
        extensions.begin();
    }
    const bool upscale = view.needsUpscale && view.upscaleSrc.IsValid();
    layout.chainOutputRT = upscale ? view.upscaleSrc : parts.core.OutputRT();
    DeclarePathOutputTargets(pipeline, parts.core, view, upscale);
    return upscale;
}

void BuildRayPathViewPipeline(RenderPipeline& pipeline, const RayViewParts& parts, RenderViewResources& view,
    CommonRenderResources& shared, const ViewPipelineExtensions& extensions, bool upscale)
{
    // パストレースの資源をグラフへ宣言し、トレース → (Game なら再構成) → HDR への書き出し → ポストのパスを登録する。
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.path;
    auto& resources = parts.core.Resources();
    const auto& layout = parts.core.Layout();
    using Kind = RenderGraphResourceKind;
    const GraphTargetId chain = upscale ? resname::UPSCALE_SRC : resname::OUTPUT;
    const auto image = MakePathImageDesc(layout);
    pipeline.DeclareTexture(resname::RAY_PATH_RESULT, state.output, image);
    pipeline.DeclareTexture(resname::RAY_PATH_SURFACE, state.firstSurface, image);
    pipeline.DeclareTexture(resname::RAY_PATH_MATERIAL, state.firstMaterial, image);
    pipeline.DeclareTexture(resname::RAY_PATH_GEOMETRY, state.firstGeometry, image);
    if (state.gameProfile) {
        pipeline.DeclareTarget(resname::GBUFFER, view.gbuffer,
            {Kind::RenderTarget, layout.width, layout.height, Format::RGBA16F, GBUFFER_COLOR_COUNT, true, false, false});
        pipeline.AddPass<GBufferPass>();
    }
    const uint64_t pixelCount = static_cast<uint64_t>(layout.width) * layout.height;
    DeclareImportedRecords(pipeline, resname::RAY_PATH_HISTORY, state.historyBuffer, pixelCount, sizeof(RayPathHistoryRecord));
    DeclareImportedRecords(pipeline, resname::RAY_PATH_IDS, state.idsBuffer, pixelCount, sizeof(RayPathIdRecord));
    DeclareRayPathLightBuffers(pipeline, state, {resname::RAY_PATH_EMITTERS, resname::RAY_PATH_DELTA_LIGHTS,
        resname::RAY_PATH_SHAPES, resname::RAY_PATH_ENVIRONMENT_TABLE});
    auto environmentDesc = image;
    environmentDesc.external = true;
    const auto* environmentTexture = resources.Get(state.environment);
    environmentDesc.width = environmentTexture ? environmentTexture->GetWidth() : 0;
    environmentDesc.height = environmentTexture ? environmentTexture->GetHeight() : 0;
    pipeline.DeclareTexture(resname::RAY_PATH_ENVIRONMENT, state.environment, environmentDesc);
    if (state.gameProfile) {
        DeclareGamePathRecords(pipeline, state, pixelCount);
    }
    if (state.gpu.instanceCount) {
        DeclarePathSceneResources(pipeline, resources, layout, state);
    }
    pipeline.AddPass<RayPathTracePass>(state, rayShared.pathShader);
    if (state.gameProfile) {
        pipeline.AddPass<RayGameReconstructionPass>(state, rayShared.gameReconstructionShader, false);
        pipeline.AddPass<RayGameReconstructionPass>(state, rayShared.gameReconstructionShader, true);
    }
    // 色を HDR の全画素へ写してから、一次ヒットの深度で該当画素だけを上書きする。
    pipeline.AddPass<RayPathColorPass>(state, shared.copyColorShader, shared.postprocPSO);
    pipeline.AddPass<RayPathResolvePass>(state, rayShared.pathResolveShader, rayShared.pathResolvePSO);
    if (parts.postProcess.bloom.enabled) {
        pipeline.AddPass<BloomPass>();
    }
    pipeline.AddPass<AutoExposurePass>();
    pipeline.AddPass<CompositePass>(chain);
    if (extensions.overlayDebug) {
        extensions.overlayDebug(chain);
    }
    if (upscale) {
        pipeline.AddPass<UpscalePass>();
    }
    if (extensions.ui) {
        extensions.ui();
    }
    SetPathOutputs(pipeline, state.gameProfile);
}

}
