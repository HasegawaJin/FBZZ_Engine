/// @file    RayTracingPipeline.cpp
/// @brief   交差診断の能力ゲートと資源登録を行う。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/Features/RayTracing/RayTracingPipeline.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Features/RayTracing/Passes/RayDebugPass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayReflectionPass.hpp>
#include <Graphics/Features/RayTracing/Passes/RayReflectionReconstructionPass.hpp>
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <algorithm>
#include <cmath>
#include "RayGraphDeclarations.hpp"

namespace fbzz::renderer {
namespace {
constexpr auto PROJECT_TLAS = "ProjectRayTLAS";
constexpr auto PROJECT_HIT_RECORDS = "ProjectRayHitRecords";
constexpr auto PROJECT_MATERIALS = "ProjectRaySurfaceMaterials";
constexpr auto PROJECT_BUFFER_PREFIX = "ProjectRayBuffer";
constexpr auto PROJECT_TEXTURE_PREFIX = "ProjectRayTexture";
}

bool NeedsRaySceneInputs(const RenderViewInputs& context)
{
    if (!context.experimentalFeaturesEnabled) {
        return false;
    }
    if (context.settings.modeRequest.mode != RenderMode::RASTER || IsRayDebugView(context.settings.viewMode)) {
        return true;
    }
    if (!context.settings.projectRayQueryInputs) {
        return false;
    }
    const auto capabilities = context.info.GetCapabilities();
    return capabilities.inlineRayQuery && capabilities.bindless;
}

ProjectRayQueryScene PrepareProjectRayQueryScene(RenderViewInputs& context, CommonRenderResources& shared, bool requested)
{
    ProjectRayQueryScene result;
    if (!requested) {
        return result;
    }
    const auto capabilities = context.info.GetCapabilities();
    if (!capabilities.inlineRayQuery || !capabilities.bindless) {
        result.status = ProjectRayQueryStatus::UNSUPPORTED;
        return result;
    }
    if (!context.experimentalFeaturesEnabled) {
        result.status = ProjectRayQueryStatus::DISABLED;
        return result;
    }
    result.status = ProjectRayQueryStatus::PREPARATION_FAILED;
    if (!context.renderInputs) {
        return result;
    }

    // レイヤーだけで対象を絞り、主カメラの視錐台や遮蔽による絞り込みは適用しない。
    const auto scene = BuildRayScene(*context.renderInputs, {context.cullingMask, true});
    result.gpu = RayTracingShared(shared).geometry.Prepare(scene, context, RaySceneUse::PROJECT);
    if (result.gpu.ready) {
        result.status = ProjectRayQueryStatus::READY;
        const bool readableVertices = std::all_of(scene.geometries.begin(), scene.geometries.end(),
            [](const RaySceneGeometry& geometry) {
                return geometry.key.vertexStride == sizeof(Vertex) && geometry.key.positionOffset == offsetof(Vertex, position);
            });
        result.coverageComplete = scene.diagnostics.empty() && scene.surfaceDiagnostics.empty() && readableVertices;
    }
    return result;
}

void ProjectRayQueryScene::DeclareResources(RenderPipeline& pipeline, ResourceManager& resources) const
{
    if (status != ProjectRayQueryStatus::READY || gpu.instanceCount == 0) {
        return;
    }
    DeclareRaySceneBuffers(pipeline, resources, gpu, {PROJECT_TLAS, PROJECT_HIT_RECORDS, PROJECT_MATERIALS, PROJECT_BUFFER_PREFIX});
    auto imported = MakeImportedDesc();
    for (size_t index = 0; index < gpu.readTextures.size(); ++index) {
        const auto* texture = resources.Get(gpu.readTextures[index]);
        imported.width = texture ? texture->GetWidth() : 0;
        imported.height = texture ? texture->GetHeight() : 0;
        pipeline.DeclareTexture(PROJECT_TEXTURE_PREFIX + std::to_string(index), gpu.readTextures[index], imported);
    }
}

void ProjectRayQueryScene::DeclareReads(PassBuilder& builder) const
{
    if (status != ProjectRayQueryStatus::READY || gpu.instanceCount == 0) {
        return;
    }
    using Purpose = RenderResourceAccessPurpose;
    builder.Read(PROJECT_TLAS, Purpose::TRACE_READ);
    builder.Read(PROJECT_HIT_RECORDS, Purpose::SHADER_READ);
    builder.Read(PROJECT_MATERIALS, Purpose::SHADER_READ);
    for (size_t index = 0; index < gpu.readBuffers.size(); ++index) {
        builder.Read(PROJECT_BUFFER_PREFIX + std::to_string(index), Purpose::SHADER_READ);
    }
    for (size_t index = 0; index < gpu.readTextures.size(); ++index) {
        builder.Read(PROJECT_TEXTURE_PREFIX + std::to_string(index), Purpose::SHADER_READ);
    }
}

bool ProjectRayQueryScene::Bind(const PassResources& resources, ComputeCall& call) const
{
    if (status != ProjectRayQueryStatus::READY || gpu.instanceCount == 0) {
        return false;
    }
    const auto topLevel = resources.AccelerationStructure(PROJECT_TLAS);
    const auto hitRecords = resources.StructuredBuffer(PROJECT_HIT_RECORDS);
    const auto materials = resources.StructuredBuffer(PROJECT_MATERIALS);
    if (topLevel != gpu.topLevel || hitRecords != gpu.hitRecords || materials != gpu.surfaceMaterials) {
        return false;
    }

    // 読み取り申告の不足で誤ったディスクリプターを束縛しないよう、変更前に照合する。
    for (size_t index = 0; index < gpu.readBuffers.size(); ++index) {
        if (resources.Buffer(PROJECT_BUFFER_PREFIX + std::to_string(index)) != gpu.readBuffers[index]) {
            return false;
        }
    }
    for (size_t index = 0; index < gpu.readTextures.size(); ++index) {
        if (resources.Texture(PROJECT_TEXTURE_PREFIX + std::to_string(index)) != gpu.readTextures[index]) {
            return false;
        }
    }

    call.accelerationStructures[srv::RAY_SCENE] = topLevel;
    call.srvBuffers[srv::RAY_HIT_RECORDS] = hitRecords;
    call.srvBuffers[srv::RAY_MATERIALS] = materials;
    call.indirectReadBuffers.insert(call.indirectReadBuffers.end(), gpu.readBuffers.begin(), gpu.readBuffers.end());
    call.indirectReadTextures.insert(call.indirectReadTextures.end(), gpu.readTextures.begin(), gpu.readTextures.end());
    return true;
}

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
bool IsProbeVolumeReady(const RenderViewInputs& context, const RenderViewResources& view, size_t slot)
{
    auto& resources = context.resources;
    const auto& volume = view.advancedGraphicsSnapshot.probeVolumes[slot];
    if (!std::isfinite(volume.intensity)) {
        return false;
    }
    if (volume.intensity <= 0) {
        return true;
    }
    const auto* texture = resources.Get(context.handles.lightProbeSH[slot]);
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

bool IsRayDiffuseIndirectReady(const RenderViewInputs& context, const RenderViewResources& view)
{
    auto& resources = context.resources;
    const auto* irradiance = resources.Get(context.handles.iblIrradiance);
    const auto& data = view.advancedGraphicsSnapshot;
    if (!view.advancedGraphicsSnapshotValid || !resources.Get(context.handles.advancedGraphicsCB)
        || !irradiance || irradiance->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || !std::isfinite(data.iblIntensity) || data.iblIntensity <= 0
        || !std::isfinite(data.iblDiffuseScale) || data.iblDiffuseScale < 0) {
        return false;
    }
    for (size_t slot = 0; slot < 2; ++slot) {
        if (!IsProbeVolumeReady(context, view, slot)) {
            return false;
        }
    }
    return true;
}

bool IsRayDebugView(ViewMode mode)
{
    return mode == ViewMode::RayHitDistance || mode == ViewMode::RayGeometricNormal
        || mode == ViewMode::RayInstanceId;
}

bool PrepareRayDebugView(RenderViewInputs& context, RenderViewResources& view, CommonRenderResources& shared)
{
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.debug;
    state.gpu = {};
    state.scene = {};
    if (!context.experimentalFeaturesEnabled) {
        return false;
    }
    rayShared.geometry.Trim(context.resources, context.frameStamp);
    if (!IsRayDebugView(context.settings.viewMode) || !context.info.GetCapabilities().inlineRayQuery
        || !context.renderInputs || !context.width || !context.height) {
        return false;
    }
    RayDebugConstants cameraConstants{};
    if (!MakeRayDebugCameraConstants(context.camera, cameraConstants)) {
        return false;
    }
    if (!context.resources.Get(rayShared.debugShader)) {
        rayShared.debugShader = context.resources.Shaders().Load("Assets/Shaders/RayTracing/RayDebug.cs.hlsl");
    }
    if (!context.resources.Get(rayShared.debugShader) || !context.resources.Get(shared.copyColorShader)
        || !context.resources.Get(shared.postprocPSO)) {
        return false;
    }
    if (!context.resources.Get(state.output) || state.width != context.width || state.height != context.height) {
        context.resources.Release(state.output);
        state.output = context.resources.RenderTargets().CreateComputeTexture(context.width, context.height);
        state.width = context.width;
        state.height = context.height;
    }
    if (!context.resources.Get(state.constants)) {
        state.constants = context.resources.Buffers().CreateConstant(sizeof(RayDebugConstants));
    }
    if (!context.resources.Get(state.output) || !context.resources.Get(state.constants)
        || context.resources.Get(state.output)->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || context.resources.Get(state.output)->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }
    state.scene = BuildRayScene(*context.renderInputs, {context.cullingMask});
    state.gpu = rayShared.geometry.Prepare(state.scene, context);
    return state.gpu.ready;
}

namespace {

/// このビューが Hybrid の反射を要求し、必要な機能と描画入力が揃っているかを返す。
bool IsRayReflectionRequested(const RenderViewInputs& context)
{
    const auto& request = context.settings.modeRequest;
    const auto capabilities = context.info.GetCapabilities();
    return context.experimentalFeaturesEnabled && request.mode == RenderMode::HYBRID && request.rayReflection
        && capabilities.inlineRayQuery && capabilities.bindless && context.renderInputs
        && context.width && context.height;
}

/// 反射の被覆条件のうち、シーン・ライティング・ポストエフェクト・パス上書きに関する部分を返す。
bool IsReflectionSceneCovered(RenderViewInputs& context, const RayReflectionViewResources& state,
    const OpaqueRenderPlan& opaquePlan)
{
    const bool covered = state.scene.diagnostics.empty() && state.scene.surfaceDiagnostics.empty()
        && opaquePlan.UsesDeferredLighting() && !context.settings.IsUnlit() && !context.settings.IsWireframe()
        && !IsRayDebugView(context.settings.viewMode) && context.rayPathLightingSupported
        && RayLightingOf(context.Lighting()).complete && context.Lighting().cloudShadowStrength == 0.0f
        && !context.settings.postProcess.fog.enabled && !context.settings.froxelFog.enabled
        && !context.settings.volumetricLight.enabled
        && !context.Environment().underwater.enabled && !context.Environment().cloudEnabled;
    if (!covered) {
        return false;
    }
    for (const auto& override : context.settings.passOverrides) {
        if (!override.enabled && (override.name == passname::RAY_REFLECTION || override.name == passname::DEFERRED_GBUFFER)) {
            return false;
        }
    }
    return true;
}

/// インスタンスを走査してガラスの有無を調べ、未対応の誘電体や頂点形式があれば被覆を外す。
/// @param[in] context 描画文脈。
/// @param[in,out] state 反射のビュー別資源。未対応の表面を診断へ足す。
/// @param[in,out] covered 被覆できるか。条件を満たさなければ false にする。
/// @return シーンにガラス (透過のある表面) があるか。
bool ScanReflectionInstances(const RenderViewInputs& context, RayReflectionViewResources& state, bool& covered)
{
    bool hasGlass = false;
    for (const auto& instance : state.scene.instances) {
        hasGlass |= instance.surface.dielectric.transmission != 0.0f;
        if (instance.surface.dielectric.transmission != 0.0f
            && !IsHybridRayDielectricSupported(instance.surface)) {
            state.scene.surfaceDiagnostics.push_back({instance.objectId, instance.sourceItem,
                SurfaceMaterialIssue::SOLID_DIELECTRIC_UNSUPPORTED});
            covered = false;
        }
        const auto& key = state.scene.geometries[instance.geometryIndex].key;
        const auto& item = context.renderInputs->items[instance.sourceItem];
        if (key.vertexStride != sizeof(Vertex) || key.positionOffset != offsetof(Vertex, position)
            || context.renderInputs->Objects()[item.Geometry().objectIndex].lodSelectionCameraIndependent) {
            covered = false;
        }
    }
    return hasGlass;
}

/// 反射用の光源・環境の入力を組み立てる。定数環境も解決して state へ書く。
/// @param[in] context 描画文脈。
/// @param[in,out] state 反射のビュー別資源。定数環境を書く。
/// @param[in] environment 環境の入力。
/// @param[in] covered シーンが被覆できているか。
/// @return パスシーンの構築に渡す照明。
RayPathLighting MakeReflectionLighting(RenderViewInputs& context, RayReflectionViewResources& state,
    const RayEnvironmentInput& environment, bool covered)
{
    RayPathLighting lighting;
    lighting.useSceneLights = true;
    lighting.lights = RayLightingOf(context.Lighting()).lights;
    lighting.supported = covered;
    state.constantEnvironmentRadiance = {};
    state.constantEnvironmentKnown = ResolveRayConstantEnvironment(context.Environment(), context.camera,
        state.constantEnvironmentRadiance);
    if (state.constantEnvironmentKnown) {
        lighting.environmentRadiance = state.constantEnvironmentRadiance;
    }
    if (environment.requested) {
        lighting.supported = lighting.supported && environment.ready && environment.pixels
            && context.resources.Get(environment.rawTexture) && std::isfinite(environment.intensity)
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
void ProveReflectionCameraOrigin(RenderViewInputs& context, RayReflectionViewResources& state,
    const RayDebugConstants& camera, bool hasGlass)
{
    state.provenAirOrigin = {camera.cameraPosition.x, camera.cameraPosition.y, camera.cameraPosition.z};
    const bool needsOriginAirProof = hasGlass && !camera.orthographic;
    if (needsOriginAirProof) {
        state.mediumCache.BindResources(context.resources);
        state.mediumCache.BeginScene(state.scene);
    }
    state.cameraOriginProvenAir = needsOriginAirProof
        && state.mediumCache.IsOriginProvenAir(state.scene, context.resources, state.provenAirOrigin);
}

/// 光源の表と環境の分布表を更新し、シェーダーから読める状態かを返す。
bool PrepareReflectionLightTables(RenderViewInputs& context, RayReflectionViewResources& state,
    const RayEnvironmentInput& environment)
{
    auto& resources = context.resources;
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
bool PrepareReflectionOutput(RenderViewInputs& context, RayReflectionViewResources& state,
    RayTracingSharedState& rayShared)
{
    if (!context.resources.Get(rayShared.reflectionShader)) {
        rayShared.reflectionShader = context.resources.Shaders().Load("Assets/Shaders/RayTracing/RayReflection.cs.hlsl");
    }
    if (!context.resources.Get(state.output) || state.width != context.width || state.height != context.height) {
        context.resources.Release(state.output);
        state.output = context.resources.RenderTargets().CreateComputeTexture(context.width, context.height);
        state.width = context.width;
        state.height = context.height;
    }
    if (!context.resources.Get(state.constants)) {
        state.constants = context.resources.Buffers().CreateConstant(sizeof(RayReflectionConstants));
    }
    const auto* output = context.resources.Get(state.output);
    return !(!context.resources.Get(rayShared.reflectionShader) || !context.resources.Get(state.constants)
        || !output || output->GetBindlessIndex() == INVALID_BINDLESS_INDEX
        || output->GetBindlessUavIndex() == INVALID_BINDLESS_INDEX);
}

/// 反射のトレースを全解像度へ戻し、半解像度のテクスチャと履歴を捨てる。
void RestoreReflectionFullResolution(RenderViewInputs& context, RayReflectionViewResources& state)
{
    context.resources.Release(state.halfRaw);
    state.halfRaw = {};
    state.resolutionDivisor = 1;
    state.traceWidth = context.width;
    state.traceHeight = context.height;
    state.reconstruction.historyValid = false;
}

/// 半解像度の生反射テクスチャを必要なら作り直し、束縛できるかを返す。
bool EnsureHalfRawTexture(RenderViewInputs& context, RayReflectionViewResources& state)
{
    auto& resources = context.resources;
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
/// @param[in,out] context 描画文脈。
/// @param[in,out] view ビュー資源。
/// @param[in,out] shared 共有資源。
void PrepareReflectionResolution(RenderViewInputs& context, RenderViewResources& view, CommonRenderResources& shared)
{
    auto& state = RayTracingView(view).reflection;
    auto& resources = context.resources;
    const auto& quality = context.settings.hybridQuality;
    if (IsHybridQualityValid(quality) && quality.reflectionResolutionDivisor == 2
        && (context.width > 1 || context.height > 1)) {
        state.resolutionDivisor = 2;
        state.traceWidth = context.width / 2 + context.width % 2;
        state.traceHeight = context.height / 2 + context.height % 2;
    }
    if (state.resolutionDivisor == 1) {
        resources.Release(state.halfRaw);
        state.halfRaw = {};
    }
    if (!PrepareRayReflectionReconstruction(context, view, shared)) {
        RestoreReflectionFullResolution(context, state);
    }
    else if (state.resolutionDivisor == 2 && !EnsureHalfRawTexture(context, state)) {
        // A failed mixed allocation restores full RAW transport and only keeps reconstruction if its smaller working set is ready.
        RestoreReflectionFullResolution(context, state);
        (void)PrepareRayReflectionReconstruction(context, view, shared);
    }
}

} // namespace

bool PrepareRayReflectionView(RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared, const OpaqueRenderPlan& opaquePlan)
{
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.reflection;
    state.scene = {};
    state.gpu = {};
    state.sceneLighting = false;
    state.diffuseIndirectEnabled = false;
    state.cameraOriginProvenAir = false;
    state.resolutionDivisor = 1;
    state.traceWidth = context.width;
    state.traceHeight = context.height;
    rayView.reflectionCovered = false;
    context.rayReflectionPlanned = false;
    context.rayReflectionReconstructionPrepared = false;
    state.reconstruction.prepared = state.reconstruction.rawSucceeded = state.reconstruction.temporalSucceeded = false;
    context.handles.rayReflectionResult = {};
    const auto reject = [&]() {
        state.reconstruction.historyValid = false;
        state.cameraOriginProvenAir = false;
        return false;
    };
    if (!IsRayReflectionRequested(context)) {
        return reject();
    }
    RayDebugConstants camera{};
    if (!MakeRayDebugCameraConstants(context.camera, camera)) {
        return reject();
    }
    state.scene = BuildRayScene(*context.renderInputs, {context.cullingMask, true});
    rayView.reflectionCovered = IsReflectionSceneCovered(context, state, opaquePlan);
    const bool hasGlass = ScanReflectionInstances(context, state, rayView.reflectionCovered);
    // Glass-free scenes retain authored instance culling and their existing unsupported-backface fallback.
    if (hasGlass && rayView.reflectionCovered) {
        state.scene = BuildRayScene(*context.renderInputs, {context.cullingMask, true, true});
    }
    const auto& environment = RayEnvironmentOf(context.Environment());
    const auto lighting = MakeReflectionLighting(context, state, environment, rayView.reflectionCovered);
    state.pathScene = state.sceneBuilder.Build(state.scene, context.resources, lighting, true);
    rayView.reflectionCovered = rayView.reflectionCovered && state.pathScene.coverageComplete;
    if (!rayView.reflectionCovered) {
        return reject();
    }
    state.gpu = rayShared.geometry.Prepare(state.scene, context);
    if (!state.gpu.ready) {
        return reject();
    }
    ProveReflectionCameraOrigin(context, state, camera, hasGlass);
    if (!PrepareReflectionLightTables(context, state, environment)) {
        return reject();
    }
    state.sceneLighting = true;
    state.diffuseIndirectEnabled = IsRayDiffuseIndirectReady(context, view);
    if (!PrepareReflectionOutput(context, state, rayShared)) {
        return reject();
    }
    context.handles.rayReflectionResult = state.output;
    context.rayReflectionPlanned = true;
    PrepareReflectionResolution(context, view, shared);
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
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_SURFACE,
        reconstruction.surfaces[reconstruction.surfaceReadIndex ^ 1u], count, sizeof(RayReflectionSurface));
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_SURFACE_PREVIOUS,
        reconstruction.surfaces[reconstruction.surfaceReadIndex], count, sizeof(RayReflectionSurface));
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_HISTORY,
        reconstruction.histories[reconstruction.surfaceReadIndex ^ 1u], count, sizeof(RayReflectionHistoryRecord));
    DeclareImportedRecords(pipeline, resname::RAY_REFLECTION_HISTORY_PREVIOUS,
        reconstruction.histories[reconstruction.surfaceReadIndex], count, sizeof(RayReflectionHistoryRecord));
}

/// IBL・ライトプローブのテクスチャを取り込み資源としてグラフへ宣言する。
void DeclareReflectionLightingTextures(RenderPipeline& pipeline, const RenderViewResources& view,
    const RenderViewInputs& context, const RayReflectionViewResources& state)
{
    const auto imported = MakeImportedDesc();
    const auto declareLightingTexture = [&](std::string_view name, ResourceHandle<TextureTag> handle) {
        auto description = imported;
        if (const auto* source = context.resources.Get(handle)) {
            description.width = source->GetWidth();
            description.height = source->GetHeight();
        }
        pipeline.DeclareTexture(std::string(name), handle, description);
    };
    declareLightingTexture(resname::RAY_REFLECTION_IRRADIANCE, context.handles.iblIrradiance);
    declareLightingTexture(resname::RAY_REFLECTION_PREFILTER, context.handles.iblPrefilter);
    declareLightingTexture(resname::RAY_REFLECTION_BRDF_LUT, context.handles.iblBrdfLut);
    for (size_t slot = 0; slot < 2; ++slot) {
        declareLightingTexture(IndexedResourceName(resname::RAY_REFLECTION_LIGHT_PROBE_PREFIX, slot),
            state.diffuseIndirectEnabled && view.advancedGraphicsSnapshot.probeVolumes[slot].intensity > 0
                ? context.handles.lightProbeSH[slot] : ResourceHandle<TextureTag>{});
    }
    for (size_t slot = 0; slot < 2; ++slot) {
        declareLightingTexture(IndexedResourceName(resname::RAY_REFLECTION_PROBE_VISIBILITY_PREFIX, slot),
            state.diffuseIndirectEnabled && view.advancedGraphicsSnapshot.probeVolumes[slot].intensity > 0
                ? context.handles.lightProbeVisibility[slot] : ResourceHandle<TextureTag>{});
    }
}

/// 環境キューブと、TLAS・ヒット表・読み取り資源をグラフへ宣言する。
void DeclareReflectionSceneResources(RenderPipeline& pipeline, const RenderViewInputs& context,
    const RayReflectionViewResources& state)
{
    auto externalTexture = MakeImportedDesc();
    if (const auto* raw = context.resources.Get(state.environment)) {
        externalTexture.width = raw->GetWidth();
        externalTexture.height = raw->GetHeight();
    }
    pipeline.DeclareTexture(resname::RAY_REFLECTION_ENVIRONMENT, state.environment, externalTexture);
    if (!state.gpu.instanceCount) {
        return;
    }
    DeclareRaySceneBuffers(pipeline, context.resources, state.gpu, {resname::RAY_SCENE_TLAS, resname::RAY_HIT_RECORDS,
        resname::RAY_SURFACE_MATERIALS, resname::RAY_READ_BUFFER_PREFIX});
    for (size_t i = 0; i < state.gpu.readTextures.size(); ++i) {
        RenderGraphResourceDesc materialTexture = externalTexture;
        materialTexture.width = materialTexture.height = 0;
        materialTexture.format = Format::RGBA8;
        if (const auto* source = context.resources.Get(state.gpu.readTextures[i])) {
            materialTexture.width = source->GetWidth();
            materialTexture.height = source->GetHeight();
        }
        pipeline.DeclareTexture(IndexedResourceName(resname::RAY_READ_TEXTURE_PREFIX, i), state.gpu.readTextures[i], materialTexture);
    }
}

/// 反射パスへ渡す光源・環境・ガラス・空気中の証明の資源をまとめる。
RayReflectionLightingResources MakeReflectionLightingResources(const RenderViewInputs& context,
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
    lighting.environmentIntensity = RayEnvironmentOf(context.Environment()).intensity;
    lighting.environmentRotation = RayEnvironmentOf(context.Environment()).rotationRadians;
    return lighting;
}

} // namespace

void BuildRayReflectionPipeline(RenderPipeline& pipeline, RenderViewResources& view,
    CommonRenderResources& shared, const RenderViewInputs& context)
{
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.reflection;
    auto& reconstruction = state.reconstruction;
    DeclareReflectionResults(pipeline, state);
    DeclareReflectionLightingTextures(pipeline, view, context, state);
    DeclareRayPathLightBuffers(pipeline, state, {resname::RAY_REFLECTION_EMITTERS, resname::RAY_REFLECTION_DELTA_LIGHTS,
        resname::RAY_REFLECTION_SHAPES, resname::RAY_REFLECTION_ENVIRONMENT_TABLE});
    DeclareReflectionSceneResources(pipeline, context, state);
    const auto lighting = MakeReflectionLightingResources(context, state);
    pipeline.AddPass<RayReflectionPass>(RayReflectionPassInputs{
        .scene = state.gpu, .constants = state.constants, .shader = rayShared.reflectionShader, .lighting = lighting,
        .reconstruction = reconstruction.prepared ? &reconstruction : nullptr, .halfRaw = state.halfRaw});
    if (reconstruction.prepared) {
        pipeline.AddPass<RayReflectionReconstructionPass>(state, rayShared.reflectionReconstructionShader, false);
        pipeline.AddPass<RayReflectionReconstructionPass>(state, rayShared.reflectionReconstructionShader, true);
    }
}

void BuildRayDebugPipeline(RenderPipeline& pipeline, RenderViewResources& view,
    CommonRenderResources& shared, ResourceManager& resources, std::string_view outputName)
{
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.debug;
    using Kind = RenderGraphResourceKind;
    RenderGraphResourceDesc texture;
    texture.kind = Kind::Texture;
    texture.width = state.width;
    texture.height = state.height;
    texture.external = false;
    texture.transient = false;
    texture.allowAliasing = false;
    pipeline.DeclareTexture(resname::RAY_DEBUG_RESULT, state.output, texture);
    if (state.gpu.instanceCount) {
        DeclareRaySceneBuffers(pipeline, resources, state.gpu, {resname::RAY_SCENE_TLAS, resname::RAY_HIT_RECORDS, {},
            resname::RAY_READ_BUFFER_PREFIX});
    }
    pipeline.AddPass<RayDebugPass>(state.gpu, state.constants, rayShared.debugShader, !state.scene.diagnostics.empty());
    pipeline.AddPass<RayDebugCopyPass>(std::string(outputName), shared.copyColorShader, shared.postprocPSO);
}
} // namespace fbzz::renderer
