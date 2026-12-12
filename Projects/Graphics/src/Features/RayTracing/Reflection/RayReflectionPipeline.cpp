/// @file    RayReflectionPipeline.cpp
/// @brief   Hybrid のレイ反射のビューの計画 (被覆の判定・光源表・出力・解像度の準備) と、反射のパスのグラフへの登録。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include <Graphics/Features/RayTracing/Reflection/RayReflectionPipeline.hpp>
#include <Graphics/Features/RayTracing/RayDebugPipeline.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/RayTracing/Passes/RayDebugPass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayReflectionPass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayReflectionReconstructionPass.hpp>
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <algorithm>
#include <cmath>
#include "../RayGraphDeclarations.hpp"

namespace fbzz::renderer {
namespace {

/// プローブボリュームの境界・係数が有限で、ワールド点を格子へ写せるかを返す。
template<class Volume>
bool IsProbeVolumeTransformValid(const Volume& volume)
{
    // ワールド点をプローブ格子へ写すための係数と境界が有限であることを確認する。
    if (!std::isfinite(volume.fade) || volume.fade < 0 || !std::isfinite(volume.normalBias)) {
        return false;
    }
    for (float value : {volume.boxMin.x, volume.boxMin.y, volume.boxMin.z}) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    for (float value : {volume.invSize.x, volume.invSize.y, volume.invSize.z}) {
        if (!std::isfinite(value) || value <= 0) {
            return false;
        }
    }
    return true;
}

/// 有効な強度を持つプローブボリューム 1 つについて、SH テクスチャが格子に合って束縛できるかを返す。
/// @param[in] resources テクスチャを引く資源の管理器。
/// @param[in] environment このフレームのライトプローブの SH テクスチャを持つ環境の状態。
/// @param[in] view プローブボリュームの写し (advancedGraphicsSnapshot) を持つビューの資源。
/// @param[in] slot 調べるプローブボリュームの番号 (0 か 1)。
/// @return 強度が 0 なら true (使わない)。使うなら、SH テクスチャが格子と一致して束縛できるときだけ true。
bool IsProbeVolumeReady(ResourceManager& resources, const RenderEnvironmentState& environment,
    const RenderViewResources& view, size_t slot)
{
    const auto& volume = view.advancedGraphicsSnapshot.probeVolumes[slot];
    if (!std::isfinite(volume.intensity)) {
        return false;
    }
    if (volume.intensity <= 0) {
        return true;
    }
    const auto* texture = resources.Get(environment.lightProbeSH[slot]);
    if (!texture || texture->GetBindlessIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }

    // SH テクスチャには、各 Z 層に対応する係数が 7 スライスずつ入る。
    if (!volume.grid[0] || !volume.grid[1] || !volume.grid[2]) {
        return false;
    }
    const bool matchesProbeGrid = texture->GetWidth() == volume.grid[0] && texture->GetHeight() == volume.grid[1]
        && texture->GetDepth() / 7u == volume.grid[2] && texture->GetDepth() % 7u == 0;
    if (!matchesProbeGrid) {
        return false;
    }
    return IsProbeVolumeTransformValid(volume);
}

} // namespace

bool IsRayDiffuseIndirectReady(ResourceManager& resources, const RenderEnvironmentState& environment,
    const RenderViewResources& view)
{
    // 反射先の拡散の間接光は、IBL の放射照度とライトプローブから読む。どれかが欠けたら使わない。
    const auto* irradiance = resources.Get(environment.iblIrradiance);
    const auto& data = view.advancedGraphicsSnapshot;
    if (!view.advancedGraphicsSnapshotValid || !resources.Get(view.advancedGraphicsCB)
        || !irradiance || irradiance->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || !std::isfinite(data.iblIntensity) || data.iblIntensity <= 0
        || !std::isfinite(data.iblDiffuseScale) || data.iblDiffuseScale < 0) {
        return false;
    }
    for (size_t slot = 0; slot < 2; ++slot) {
        if (!IsProbeVolumeReady(resources, environment, view, slot)) {
            return false;
        }
    }
    return true;
}

namespace {

/// このビューが Hybrid の反射を要求し、必要な機能と描画入力が揃っているかを返す。
bool IsRayReflectionRequested(const RayViewParts& parts)
{
    const auto& request = parts.modeRequest;
    const auto& frame = parts.core.PassInputs();
    const auto& layout = parts.core.Layout();
    const auto capabilities = parts.core.Info().GetCapabilities();
    return frame.experimentalFeaturesEnabled && request.mode == RenderMode::HYBRID && request.rayReflection
        && capabilities.inlineRayQuery && capabilities.bindless && frame.renderInputs
        && layout.width && layout.height;
}

/// 反射の被覆条件のうち、シーン・ライティング・ポストエフェクト・パス上書きに関する部分を返す。
/// @param[in] parts 効果の計画が読む部品 (照明・環境・表示モード・霧と体積光の設定・パスの上書き)。
/// @param[in] scene 反射の対象集合。集めるときに見つかった未対応の入力 (診断) を読む。
/// @param[in] opaquePlan 不透明の描き方。反射の結果はディファード照明が読むので、ディファードでだけ被覆できる。
/// @return すべての条件を満たせば true。
bool IsReflectionSceneCovered(const RayViewParts& parts, const RayScene& scene, const OpaqueRenderPlan& opaquePlan)
{
    const auto& frame = parts.core.PassInputs();
    const bool covered = scene.diagnostics.empty() && scene.surfaceDiagnostics.empty()
        && opaquePlan.UsesDeferredLighting() && !parts.plan.IsUnlit() && !parts.plan.IsWireframe()
        && !IsRayDebugView(parts.plan.viewMode) && !parts.environment.weatherAltersSurfaces
        && RayLightingOf(frame.Lighting()).complete && frame.Lighting().cloudShadowStrength == 0.0f
        && !parts.postProcess.fog.enabled && !parts.froxelFog.enabled
        && !parts.volumetricLight.enabled
        && !frame.Environment().underwater.enabled && !frame.Environment().cloudEnabled;
    if (!covered) {
        return false;
    }
    // 反射とその入力 (GBuffer) のパスが、パス単位の上書きで無効にされていたら被覆できない。
    for (const auto& override : parts.graph.passOverrides) {
        if (!override.enabled && (override.name == passname::RAY_REFLECTION || override.name == passname::DEFERRED_GBUFFER)) {
            return false;
        }
    }
    return true;
}

/// インスタンスを走査してガラスの有無を調べ、未対応の誘電体や頂点形式があれば被覆を外す。
/// @param[in] source レイシーンを集めた元の描画入力。インスタンスの元の描画項目とオブジェクトを引く。
/// @param[in,out] scene 反射の対象集合。未対応の表面を診断へ足す。
/// @param[in,out] covered 被覆できるか。条件を満たさなければ false にする。
/// @return シーンにガラス (透過のある表面) があるか。
bool ScanReflectionInstances(const RenderInputs& source, RayScene& scene, bool& covered)
{
    bool hasGlass = false;
    for (const auto& instance : scene.instances) {
        // 透過のある表面はガラス。Hybrid が扱えない誘電体なら、診断に残して反射全体を従来の経路へ戻す。
        hasGlass |= instance.surface.dielectric.transmission != 0.0f;
        if (instance.surface.dielectric.transmission != 0.0f
            && !IsHybridRayDielectricSupported(instance.surface)) {
            scene.surfaceDiagnostics.push_back({instance.objectId, instance.sourceItem,
                SurfaceMaterialIssue::SOLID_DIELECTRIC_UNSUPPORTED});
            covered = false;
        }
        // シェーダーは標準の頂点形式の位置を読む。カメラに依らず LOD を選ぶオブジェクトはレイと見た目が食い違うので外す。
        const auto& key = scene.geometries[instance.geometryIndex].key;
        const auto& item = source.items[instance.sourceItem];
        if (key.vertexStride != sizeof(Vertex) || key.positionOffset != offsetof(Vertex, position)
            || source.Objects()[item.Geometry().objectIndex].lodSelectionCameraIndependent) {
            covered = false;
        }
    }
    return hasGlass;
}

/// 反射用の光源・環境の入力を組み立てる。定数環境も解決して state へ書く。
/// @param[in] core ビューの共通部分 (照明・環境の入力・カメラ・資源)。
/// @param[in,out] state 反射のビュー別資源。定数環境を書く。
/// @param[in] environment 環境の入力。
/// @param[in] covered シーンが被覆できているか。
/// @return パスシーンの構築に渡す照明。
RayPathLighting MakeReflectionLighting(const ViewCore& core, RayReflectionViewResources& state,
    const RayEnvironmentInput& environment, bool covered)
{
    const auto& frame = core.PassInputs();
    RayPathLighting lighting;
    lighting.useSceneLights = true;
    lighting.lights = RayLightingOf(frame.Lighting()).lights;
    lighting.supported = covered;
    state.constantEnvironmentRadiance = {};
    state.constantEnvironmentKnown = ResolveRayConstantEnvironment(frame.Environment(), core.GetCamera(),
        state.constantEnvironmentRadiance);
    if (state.constantEnvironmentKnown) {
        lighting.environmentRadiance = state.constantEnvironmentRadiance;
    }
    if (environment.requested) {
        lighting.supported = lighting.supported && environment.ready && environment.pixels
            && core.Resources().Get(environment.rawTexture) && std::isfinite(environment.intensity)
            && environment.intensity >= 0 && std::isfinite(environment.rotationRadians);
        if (environment.pixels) {
            lighting.environmentContentVersion = environment.pixels->contentVersion;
            lighting.environmentRotation = environment.rotationRadians;
            lighting.environmentIntensity = environment.intensity;
        }
    }
    return lighting;
}

/// カメラ原点が中実媒質の外 (空気中) にあることを、ガラスがあるときだけ検証して state へ書く。
/// @param[in,out] resources 媒質の判定で形状を読む資源の管理器。
/// @param[in,out] state 反射のビュー別資源。証明した原点と結果を書く。
/// @param[in] camera 現在のカメラの基底。
/// @param[in] hasGlass 対象集合にガラスがあるか。無ければ証明しない。
void ProveReflectionCameraOrigin(ResourceManager& resources, RayReflectionViewResources& state,
    const RayDebugConstants& camera, bool hasGlass)
{
    state.provenAirOrigin = {camera.cameraPosition.x, camera.cameraPosition.y, camera.cameraPosition.z};
    const bool needsOriginAirProof = hasGlass && !camera.orthographic;
    if (needsOriginAirProof) {
        state.mediumCache.BindResources(resources);
        state.mediumCache.BeginScene(state.scene);
    }
    state.cameraOriginProvenAir = needsOriginAirProof
        && state.mediumCache.IsOriginProvenAir(state.scene, resources, state.provenAirOrigin);
}

/// 光源の表と環境の分布表を更新し、シェーダーから読める状態かを返す。
/// @param[in,out] resources 表を作り直す資源の管理器。
/// @param[in,out] state 反射のビュー別資源。光源の表・環境の分布表を持つ。
/// @param[in] environment 環境の入力 (環境光を使うか)。
/// @return 必要な表がすべて bindless で読めるなら true。
bool PrepareReflectionLightTables(ResourceManager& resources, RayReflectionViewResources& state,
    const RayEnvironmentInput& environment)
{
    if (state.pathScene.emitters.size() > UINT32_MAX || state.pathScene.deltaLights.size() > UINT32_MAX
        || state.pathScene.shapes.size() > UINT32_MAX) {
        return false;
    }
    RefreshRayPathLightBuffers(resources, state);
    if (!RefreshRayEnvironmentTable(resources, environment, state)) {
        return false;
    }
    const auto tableReady = [&](ResourceHandle<StructuredBufferTag> table, bool required) {
        return !required || (resources.Get(table) && resources.Get(table)->GetBindlessIndex() != INVALID_BINDLESS_INDEX);
    };
    return !(!tableReady(state.emitters, !state.pathScene.emitters.empty())
        || !tableReady(state.deltaLights, !state.pathScene.deltaLights.empty())
        || !tableReady(state.shapes, !state.pathScene.shapes.empty())
        || !tableReady(state.environmentTable, environment.requested)
        || (environment.requested && resources.Get(state.environment)->GetBindlessIndex() == INVALID_BINDLESS_INDEX));
}

/// 反射のシェーダー・出力テクスチャ・定数バッファを用意し、すべて束縛できるかを返す。
/// @param[in,out] resources 資源の管理器。
/// @param[in] layout ビューの内部解像度。出力テクスチャの大きさ。
/// @param[in,out] state 反射のビュー別資源。出力と定数バッファを持つ。
/// @param[in,out] rayShared RT の共有状態。反射のシェーダーを一度だけ読み込んで持つ。
/// @return すべて bindless で束縛できるなら true。
bool PrepareReflectionOutput(ResourceManager& resources, const RenderViewLayout& layout, RayReflectionViewResources& state,
    RayTracingSharedState& rayShared)
{
    if (!resources.Get(rayShared.reflectionShader)) {
        rayShared.reflectionShader = resources.Shaders().Load("Assets/Shaders/RayTracing/RayReflection.cs.hlsl");
    }
    // 解像度が変わったら出力テクスチャを作り直す。
    if (!resources.Get(state.output) || state.width != layout.width || state.height != layout.height) {
        resources.Release(state.output);
        state.output = resources.RenderTargets().CreateComputeTexture(layout.width, layout.height);
        state.width = layout.width;
        state.height = layout.height;
    }
    if (!resources.Get(state.constants)) {
        state.constants = resources.Buffers().CreateConstant(sizeof(RayReflectionConstants));
    }
    const auto* output = resources.Get(state.output);
    return !(!resources.Get(rayShared.reflectionShader) || !resources.Get(state.constants)
        || !output || output->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || output->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX);
}

/// 反射のトレースを全解像度へ戻し、半解像度のテクスチャと履歴を捨てる。
void RestoreReflectionFullResolution(ResourceManager& resources, const RenderViewLayout& layout,
    RayReflectionViewResources& state)
{
    resources.Release(state.halfRaw);
    state.halfRaw = {};
    state.resolutionDivisor = 1;
    state.traceWidth = layout.width;
    state.traceHeight = layout.height;
    state.reconstruction.historyValid = false;
}

/// 半解像度の生反射テクスチャを必要なら作り直し、束縛できるかを返す。
bool EnsureHalfRawTexture(ResourceManager& resources, RayReflectionViewResources& state)
{
    const auto* current = resources.Get(state.halfRaw);
    if (!current || current->GetWidth() != state.traceWidth || current->GetHeight() != state.traceHeight) {
        resources.Release(state.halfRaw);
        state.halfRaw = resources.RenderTargets().CreateComputeTexture(state.traceWidth, state.traceHeight);
    }
    const auto* halfRaw = resources.Get(state.halfRaw);
    return !(!halfRaw || halfRaw->GetWidth() != state.traceWidth || halfRaw->GetHeight() != state.traceHeight
        || halfRaw->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || halfRaw->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX);
}

/// 品質設定から反射トレースの解像度を決め、再構成資源と半解像度資源を整える。
/// @param[in] parts 効果の計画が読む部品 (解像度・Hybrid の品質)。
/// @param[in,out] screenSpace 計画値の書き込み先。再構成を準備できたか (externalReflectionReconstructionPrepared) を書く。
/// @param[in,out] view ビュー資源。
/// @param[in,out] shared 共有資源。
void PrepareReflectionResolution(const RayViewParts& parts, RenderScreenSpaceState& screenSpace, RenderViewResources& view,
    CommonRenderResources& shared)
{
    auto& state = RayTracingView(view).reflection;
    auto& resources = parts.core.Resources();
    const auto& layout = parts.core.Layout();
    const auto& quality = parts.hybridQuality;
    if (IsHybridQualityValid(quality) && quality.reflectionResolutionDivisor == 2
        && (layout.width > 1 || layout.height > 1)) {
        state.resolutionDivisor = 2;
        state.traceWidth = layout.width / 2 + layout.width % 2;
        state.traceHeight = layout.height / 2 + layout.height % 2;
    }
    if (state.resolutionDivisor == 1) {
        resources.Release(state.halfRaw);
        state.halfRaw = {};
    }
    if (!PrepareRayReflectionReconstruction(parts, screenSpace, view, shared)) {
        RestoreReflectionFullResolution(resources, layout, state);
    }
    else if (state.resolutionDivisor == 2 && !EnsureHalfRawTexture(resources, state)) {
        // A failed mixed allocation restores full RAW transport and only keeps reconstruction if its smaller working set is ready.
        RestoreReflectionFullResolution(resources, layout, state);
        (void)PrepareRayReflectionReconstruction(parts, screenSpace, view, shared);
    }
}

} // namespace

bool PrepareRayReflectionView(const RayViewParts& parts, RayTracingScene& rayScene, RenderScreenSpaceState& screenSpace,
    RenderViewResources& view, CommonRenderResources& shared, const OpaqueRenderPlan& opaquePlan)
{
    // ビューの準備の段で、このビューが Hybrid のレイ反射を記録できるかを決め、そのための資源を揃える。
    // 被覆 (シーン・照明・設定がレイで正しく描ける範囲か) を確かめてから、加速構造・光源表・出力を準備する。
    // 1 つでも欠けたら false を返し、ディファード照明は従来の反射 (SSR・IBL) で描く。
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.reflection;
    auto& resources = parts.core.Resources();
    const auto& layout = parts.core.Layout();
    state.scene = {};
    state.gpu = {};
    state.sceneLighting = false;
    state.diffuseIndirectEnabled = false;
    state.cameraOriginProvenAir = false;
    state.resolutionDivisor = 1;
    state.traceWidth = layout.width;
    state.traceHeight = layout.height;
    rayView.reflectionCovered = false;
    screenSpace.specularProvider = SpecularProvider::RASTER;
    screenSpace.externalReflectionReconstructionPrepared = false;
    state.reconstruction.prepared = state.reconstruction.rawSucceeded = state.reconstruction.temporalSucceeded = false;
    const auto reject = [&]() {
        state.reconstruction.historyValid = false;
        state.cameraOriginProvenAir = false;
        return false;
    };
    if (!IsRayReflectionRequested(parts)) {
        return reject();
    }
    RayDebugConstants camera{};
    if (!MakeRayDebugCameraConstants(parts.core.GetCamera(), camera)) {
        return reject();
    }

    // 描画を許すレイヤーの物を、中実誘電体も集める規則で集めた対象集合を受け取り、被覆を確かめる。
    // 集合はフレーム × 対象集合ごとに 1 回だけ作られ、同じフレームの別のビュー・パストレースと共有する。
    const auto& source = *parts.core.PassInputs().renderInputs;
    const RaySceneDevice device{parts.core};
    RaySceneRequest request{parts.core.CullingMask(), RaySceneRule::SOLID_DIELECTRICS};
    state.scene = rayScene.FrameScene(device, source, request);
    rayView.reflectionCovered = IsReflectionSceneCovered(parts, state.scene, opaquePlan);
    const bool hasGlass = ScanReflectionInstances(source, state.scene, rayView.reflectionCovered);
    // Glass-free scenes retain authored instance culling and their existing unsupported-backface fallback.
    if (hasGlass && rayView.reflectionCovered) {
        request.rule = RaySceneRule::HYBRID_CANDIDATES;
        state.scene = rayScene.FrameScene(device, source, request);
    }
    const auto& environment = RayEnvironmentOf(parts.core.PassInputs().Environment());
    const auto lighting = MakeReflectionLighting(parts.core, state, environment, rayView.reflectionCovered);
    state.pathScene = state.sceneBuilder.Build(state.scene, resources, lighting, true);
    rayView.reflectionCovered = rayView.reflectionCovered && state.pathScene.coverageComplete;
    if (!rayView.reflectionCovered) {
        return reject();
    }

    // シーン単位の加速構造 (BLAS・TLAS) と表を準備し、ビューの光源表・出力を揃える。
    state.gpu = rayScene.FrameGpu(device, source, request);
    if (!state.gpu.ready) {
        return reject();
    }
    ProveReflectionCameraOrigin(resources, state, camera, hasGlass);
    if (!PrepareReflectionLightTables(resources, state, environment)) {
        return reject();
    }
    state.sceneLighting = true;
    state.diffuseIndirectEnabled = IsRayDiffuseIndirectReady(resources, parts.environment, view);
    if (!PrepareReflectionOutput(resources, layout, state, rayShared)) {
        return reject();
    }
    screenSpace.specularProvider = SpecularProvider::RAY_TRACED;
    PrepareReflectionResolution(parts, screenSpace, view, shared);
    return true;
}

namespace {

/// 反射の結果・生の結果・半解像度の生結果と、再構成の面・履歴をグラフへ宣言する。
void DeclareReflectionResults(RenderPipeline& pipeline, const RayReflectionViewResources& state)
{
    RenderGraphResourceDesc texture;
    texture.kind = RenderGraphResourceKind::Texture;
    texture.width = state.width;
    texture.height = state.height;
    texture.format = Format::RGBA16F;
    texture.transient = false;
    texture.allowAliasing = false;
    const auto& reconstruction = state.reconstruction;
    pipeline.DeclareTexture(resname::EXTERNAL_REFLECTION_RESULT, reconstruction.prepared ? reconstruction.output : state.output, texture);
    if (!reconstruction.prepared) {
        return;
    }
    pipeline.DeclareTexture(resname::EXTERNAL_REFLECTION_RAW, state.output, texture);
    if (state.resolutionDivisor == 2) {
        auto halfTexture = texture;
        halfTexture.width = state.traceWidth;
        halfTexture.height = state.traceHeight;
        pipeline.DeclareTexture(resname::RAY_REFLECTION_HALF_RAW, state.halfRaw, halfTexture);
    }
    const uint64_t count = static_cast<uint64_t>(state.width) * state.height;
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_SURFACE.Current(),
        reconstruction.surfaces[reconstruction.surfaceReadIndex ^ 1u], count, sizeof(RayReflectionSurface));
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_SURFACE.Previous(),
        reconstruction.surfaces[reconstruction.surfaceReadIndex], count, sizeof(RayReflectionSurface));
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_HISTORY.Current(),
        reconstruction.histories[reconstruction.surfaceReadIndex ^ 1u], count, sizeof(RayReflectionHistoryRecord));
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_HISTORY.Previous(),
        reconstruction.histories[reconstruction.surfaceReadIndex], count, sizeof(RayReflectionHistoryRecord));
}

/// IBL・ライトプローブのテクスチャを取り込み資源としてグラフへ宣言する。
/// @param[in,out] pipeline 宣言先のグラフ。
/// @param[in] parts 資源の管理器・IBL とライトプローブのテクスチャ (環境の状態)・空の持ち主 (BRDF の表)。
/// @param[in] view プローブボリュームの強度 (使うプローブだけ宣言する)。
/// @param[in] state 反射のビュー別資源。拡散の間接光を使うか。
void DeclareReflectionLightingTextures(RenderPipeline& pipeline, const RayViewParts& parts, const RenderViewResources& view,
    const RayReflectionViewResources& state)
{
    const auto& environment = parts.environment;
    const auto imported = MakeImportedDesc();
    const auto declareLightingTexture = [&](GraphTextureId id, ResourceHandle<TextureTag> handle) {
        auto description = imported;
        if (const auto* source = parts.core.Resources().Get(handle)) {
            description.width = source->GetWidth();
            description.height = source->GetHeight();
        }
        pipeline.DeclareTexture(id, handle, description);
    };
    declareLightingTexture(resname::RAY_REFLECTION_IRRADIANCE, environment.iblIrradiance);
    declareLightingTexture(resname::RAY_REFLECTION_PREFILTER, environment.iblPrefilter);
    declareLightingTexture(resname::RAY_REFLECTION_BRDF_LUT, parts.core.Owner<SkyResources>().iblBrdfLut);
    for (size_t slot = 0; slot < 2; ++slot) {
        declareLightingTexture(resname::RAY_REFLECTION_LIGHT_PROBES.At(slot),
            state.diffuseIndirectEnabled && view.advancedGraphicsSnapshot.probeVolumes[slot].intensity > 0
                ? environment.lightProbeSH[slot] : ResourceHandle<TextureTag>{});
    }
    for (size_t slot = 0; slot < 2; ++slot) {
        declareLightingTexture(resname::RAY_REFLECTION_PROBE_VISIBILITY.At(slot),
            state.diffuseIndirectEnabled && view.advancedGraphicsSnapshot.probeVolumes[slot].intensity > 0
                ? environment.lightProbeVisibility[slot] : ResourceHandle<TextureTag>{});
    }
}

/// 環境キューブと、TLAS・ヒット表・読み取り資源をグラフへ宣言する。
/// @param[in,out] pipeline 宣言先のグラフ。
/// @param[in,out] resources テクスチャの寸法を引く資源の管理器。
/// @param[in] state 反射のビュー別資源。環境キューブとレイシーンの GPU 公開結果を持つ。
void DeclareReflectionSceneResources(RenderPipeline& pipeline, ResourceManager& resources,
    const RayReflectionViewResources& state)
{
    auto externalTexture = MakeImportedDesc();
    if (const auto* raw = resources.Get(state.environment)) {
        externalTexture.width = raw->GetWidth();
        externalTexture.height = raw->GetHeight();
    }
    pipeline.DeclareTexture(resname::RAY_REFLECTION_ENVIRONMENT, state.environment, externalTexture);
    if (!state.gpu.instanceCount) {
        return;
    }
    auto& rayScene = resources.Lifetime().AcquireOwnedSystem<RayTracingScene>();
    ImportRayScene(pipeline, rayScene, resources, state.gpu, {resname::RAY_SCENE_TLAS, resname::RAY_HIT_RECORDS,
        resname::RAY_SURFACE_MATERIALS, resname::RAY_READ_BUFFERS});
    for (size_t i = 0; i < state.gpu.readTextures.size(); ++i) {
        RenderGraphResourceDesc materialTexture = externalTexture;
        materialTexture.width = materialTexture.height = 0;
        materialTexture.format = Format::RGBA8;
        if (const auto* source = resources.Get(state.gpu.readTextures[i])) {
            materialTexture.width = source->GetWidth();
            materialTexture.height = source->GetHeight();
        }
        pipeline.DeclareTexture(resname::RAY_READ_TEXTURES.At(i), state.gpu.readTextures[i], materialTexture);
    }
}

/// 反射パスへ渡す光源・環境・ガラス・空気中の証明の資源をまとめる。
/// @param[in] environment このフレームの環境の入力。環境光の強さと回転を読む。
/// @param[in] state 反射のビュー別資源。
/// @return 反射パスの照明の入力。
RayReflectionLightingResources MakeReflectionLightingResources(const RenderEnvironmentInput& environment,
    const RayReflectionViewResources& state)
{
    RayReflectionLightingResources lighting;
    lighting.emitters = state.emitters;
    lighting.deltaLights = state.deltaLights;
    lighting.shapes = state.shapes;
    lighting.environment = state.environment;
    lighting.environmentTable = state.environmentTable;
    lighting.sceneLighting = state.sceneLighting;
    lighting.diffuseIndirectEnabled = state.diffuseIndirectEnabled;
    lighting.glassEnabled = std::any_of(state.scene.instances.begin(), state.scene.instances.end(),
        [](const RaySceneInstance& instance) { return IsHybridRayDielectricSupported(instance.surface); });
    lighting.cameraOriginProvenAir = state.cameraOriginProvenAir;
    lighting.provenAirOrigin = state.provenAirOrigin;
    lighting.constantEnvironmentKnown = state.constantEnvironmentKnown;
    lighting.constantEnvironmentRadiance = state.constantEnvironmentRadiance;
    lighting.emitterCount = static_cast<uint32_t>(state.pathScene.emitters.size());
    lighting.deltaLightCount = static_cast<uint32_t>(state.pathScene.deltaLights.size());
    lighting.shapeCount = static_cast<uint32_t>(state.pathScene.shapes.size());
    lighting.environmentTableCount = static_cast<uint32_t>(state.environmentDistribution.records.size());
    lighting.environmentFaceSize = state.environmentDistribution.faceSize;
    lighting.environmentIntensity = RayEnvironmentOf(environment).intensity;
    lighting.environmentRotation = RayEnvironmentOf(environment).rotationRadians;
    return lighting;
}

} // namespace

void BuildRayReflectionPipeline(RenderPipeline& pipeline, const RayViewParts& parts, const RenderScreenSpaceState& screenSpace,
    RenderViewResources& view, CommonRenderResources& shared)
{
    // GBuffer の後・ディファード照明の前に、レイ反射の資源をグラフへ宣言し、反射と再構成のパスを登録する。
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.reflection;
    auto& reconstruction = state.reconstruction;
    DeclareReflectionResults(pipeline, state);
    DeclareReflectionLightingTextures(pipeline, parts, view, state);
    DeclareRayPathLightBuffers(pipeline, state, {resname::RAY_REFLECTION_EMITTERS, resname::RAY_REFLECTION_DELTA_LIGHTS,
        resname::RAY_REFLECTION_SHAPES, resname::RAY_REFLECTION_ENVIRONMENT_TABLE});
    DeclareReflectionSceneResources(pipeline, parts.core.Resources(), state);
    const auto lighting = MakeReflectionLightingResources(parts.core.PassInputs().Environment(), state);
    const auto& probeVisibility = parts.environment.lightProbeVisibility;
    pipeline.AddPass<RayReflectionPass>(RayReflectionPassInputs{
        .scene = state.gpu, .constants = state.constants, .shader = rayShared.reflectionShader, .lighting = lighting,
        .reconstruction = reconstruction.prepared ? &reconstruction : nullptr, .halfRaw = state.halfRaw,
        .screenFirstReflection = screenSpace.IsScreenFirstReflectionPlanned(),
        .probeVisibility = {probeVisibility[0].IsValid(), probeVisibility[1].IsValid()}});
    if (reconstruction.prepared) {
        pipeline.AddPass<RayReflectionReconstructionPass>(state, rayShared.reflectionReconstructionShader, false);
        pipeline.AddPass<RayReflectionReconstructionPass>(state, rayShared.reflectionReconstructionShader, true);
    }
}

} // namespace fbzz::renderer
