/// @file    RayReflectionReconstructionResources.cpp
/// @brief   完全な内容キーと検証済み camera-motion 履歴を準備する。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/Features/RayTracing/Reflection/RayReflectionReconstructionResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Features/RayTracing/Passes/RayDebugPass.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <bit>
#include <limits>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>

namespace fbzz::renderer {
namespace {
void AppendVersion(std::vector<uint32_t>& key, uint64_t value)
{
    key.push_back(static_cast<uint32_t>(value));
    key.push_back(static_cast<uint32_t>(value >> 32));
}
/// @brief 世代の印をキーへ足す。Manager と世代のどちらが変わってもキーが変わる。
void AppendEpoch(std::vector<uint32_t>& key, ResourceEpoch epoch)
{
    AppendVersion(key, epoch.GetInstanceId());
    AppendVersion(key, epoch.GetGeneration());
}
void AppendFloat(std::vector<uint32_t>& key, float value)
{
    key.push_back(std::bit_cast<uint32_t>(value));
}
void AppendTexture(std::vector<uint32_t>& key, ResourceHandle<TextureTag> handle,
    ResourceManager& resources, bool& knownContent, const RenderTexturePublication* publication = nullptr)
{
    key.push_back(handle.id);
    key.push_back(handle.gen);
    const auto* texture = resources.Get(handle);
    const auto version = texture ? texture->GetContentVersion() : 0;
    AppendVersion(key, version);
    if (handle.IsValid() && !texture) {
        knownContent = false;
    }
    if (texture && !version && (!publication || !publication->Matches(handle, &resources))) {
        knownContent = false;
    }
}
/// 再構成の解像度まわりの値。半解像度のときは生の反射トレースが縮む。
struct ReconstructionExtent {
    bool halfResolution = false; ///< 生の反射トレースを半解像度で行うか。
    uint32_t traceWidth = 0; ///< 生の反射トレースの幅 [px]。
    uint32_t traceHeight = 0; ///< 生の反射トレースの高さ [px]。
    uint64_t tracePixelCount = 0; ///< 生の反射トレースの画素数。
};
/// 定数バッファへ渡す値を決める入力。履歴のリセット判定の結果をまとめる。
struct ReconstructionConstantsInput {
    RayDebugConstants basis{}; ///< 現在のカメラの基底。
    ReconstructionExtent extent; ///< 解像度まわりの値。
    bool reset = false; ///< 履歴を全部捨てるか。
    bool knownContent = false; ///< 時間再構成を許す内容か。
    bool cameraMotion = false; ///< カメラの姿勢が前フレームから変わったか。
};
/// 再構成の通し (時間・空間) をユーザー設定が無効にしているかを返す。
/// @param[in] context 描画文脈。
/// @return どちらかのパスが無効化されていれば true。
bool IsReconstructionPassDisabled(const RenderViewInputs& context)
{
    for (const auto& override : context.settings.graph.passOverrides) {
        if (!override.enabled && (override.name == passname::RAY_REFLECTION_TEMPORAL || override.name == passname::RAY_REFLECTION_SPATIAL)) {
            return true;
        }
    }
    return false;
}
/// 生の反射トレースの解像度を求める。
/// @param[in] context 描画文脈。
/// @param[in] resolutionDivisor 反射トレースの解像度の除数。
/// @return 解像度まわりの値。
ReconstructionExtent MakeReconstructionExtent(const RenderViewInputs& context, uint32_t resolutionDivisor)
{
    ReconstructionExtent extent;
    extent.halfResolution = resolutionDivisor == 2;
    extent.traceWidth = extent.halfResolution ? context.width / 2 + context.width % 2 : context.width;
    extent.traceHeight = extent.halfResolution ? context.height / 2 + context.height % 2 : context.height;
    extent.tracePixelCount = static_cast<uint64_t>(extent.traceWidth) * extent.traceHeight;
    return extent;
}
/// 面・履歴・出力の資源を解放して空のハンドルへ戻す。
/// @param[in,out] resources 資源管理。
/// @param[in,out] state 再構成のビュー別資源。
void ReleaseReconstructionStorage(ResourceManager& resources, RayReflectionReconstructionViewResources& state)
{
    for (const auto surface : state.surfaces) {
        resources.Release(surface);
    }
    for (const auto history : state.histories) {
        resources.Release(history);
    }
    resources.Release(state.output);
    state.surfaces = {};
    state.histories = {};
    state.output = {};
}
/// 構造化バッファが指定の要素間隔と十分な要素数を持つかを返す。
bool IsStorageReady(ResourceManager& resources, ResourceHandle<StructuredBufferTag> handle, uint32_t stride, uint64_t pixelCount)
{
    const auto* buffer = resources.Get(handle);
    return buffer && buffer->GetStride() == stride && buffer->GetElementCount() >= pixelCount;
}
/// IsStorageReady に加え、SRV と UAV の bindless 添字が有効かを返す。
bool IsStorageBound(ResourceManager& resources, ResourceHandle<StructuredBufferTag> handle, uint32_t stride, uint64_t pixelCount)
{
    const auto* buffer = resources.Get(handle);
    return IsStorageReady(resources, handle, stride, pixelCount)
        && buffer->GetBindlessIndex() != INVALID_BINDLESS_INDEX
        && buffer->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
}
/// 面 2 枚・履歴 2 枚・出力がすべて必要な大きさで生きているかを返す。
bool IsReconstructionStorageReady(ResourceManager& resources, const RayReflectionReconstructionViewResources& state, uint64_t pixelCount)
{
    return IsStorageReady(resources, state.surfaces[0], sizeof(RayReflectionSurface), pixelCount)
        && IsStorageReady(resources, state.surfaces[1], sizeof(RayReflectionSurface), pixelCount)
        && IsStorageReady(resources, state.histories[0], sizeof(RayReflectionHistoryRecord), pixelCount)
        && IsStorageReady(resources, state.histories[1], sizeof(RayReflectionHistoryRecord), pixelCount)
        && resources.Get(state.output);
}
/// 解像度が変わったか資源が欠けたときに、面・履歴・出力を作り直す。
/// @param[in,out] context 描画文脈。
/// @param[in,out] state 再構成のビュー別資源。
/// @param[in] pixelCount シーン解像度の画素数。
void RecreateReconstructionStorage(RenderViewInputs& context, RayReflectionReconstructionViewResources& state, uint64_t pixelCount)
{
    auto& resources = context.resources;
    ReleaseReconstructionStorage(resources, state);
    state.historyValid = false;
    state.surfaceReadIndex = 0;
    const auto count = static_cast<uint32_t>(pixelCount);
    // Null initial data avoids an in-frame upload/Flush; resetHistory writes every output record before reading it.
    for (auto& surface : state.surfaces) {
        surface = resources.Buffers().CreateRWStructured(nullptr, count, sizeof(RayReflectionSurface));
    }
    for (auto& history : state.histories) {
        history = resources.Buffers().CreateRWStructured(nullptr, count, sizeof(RayReflectionHistoryRecord));
    }
    state.output = resources.RenderTargets().CreateComputeTexture(context.width, context.height);
    state.width = context.width;
    state.height = context.height;
}
/// 面・履歴・出力・定数バッファがシェーダーから読み書きできる状態かを返す。
bool IsReconstructionStorageBound(ResourceManager& resources, const RayReflectionReconstructionViewResources& state, uint64_t pixelCount)
{
    const auto* output = resources.Get(state.output);
    return resources.Get(state.constants) && state.surfaceReadIndex < state.surfaces.size()
        && IsStorageBound(resources, state.surfaces[0], sizeof(RayReflectionSurface), pixelCount)
        && IsStorageBound(resources, state.surfaces[1], sizeof(RayReflectionSurface), pixelCount)
        && IsStorageBound(resources, state.histories[0], sizeof(RayReflectionHistoryRecord), pixelCount)
        && IsStorageBound(resources, state.histories[1], sizeof(RayReflectionHistoryRecord), pixelCount) && output
        && output->GetBindlessIndex() != INVALID_BINDLESS_INDEX && output->GetBindlessUavIndex() != INVALID_BINDLESS_INDEX;
}
/// 内容キーの先頭部分 (シーン版・カメラ・品質・解像度) を足す。
/// @param[in,out] key 内容キー。
/// @param[in] context 描画文脈。
/// @param[in] reflection 反射のビュー別資源。
/// @param[in] extent 解像度まわりの値。
void AppendSceneAndQualityKey(std::vector<uint32_t>& key, const RenderViewInputs& context,
    const RayReflectionViewResources& reflection, const ReconstructionExtent& extent)
{
    const auto& quality = context.settings.hybridQuality;
    const auto& camera = context.camera;
    AppendVersion(key, reflection.scene.sceneGeneration);
    AppendVersion(key, reflection.pathScene.contentRevision);
    AppendVersion(key, context.resources.Shaders().Version());
    AppendEpoch(key, context.resources.Lifetime().CurrentEpoch());
    key.push_back(context.width);
    key.push_back(context.height);
    key.push_back(context.cullingMask);
    for (float value : {camera.m_fovY, camera.m_aspect, camera.m_near, camera.m_far, camera.m_orthoHeight}) {
        AppendFloat(key, value);
    }
    key.push_back(static_cast<uint32_t>(camera.m_projection));
    key.push_back(quality.reflectionSamples);
    key.push_back(quality.historyLimit);
    key.push_back(quality.spatialRadius);
    key.push_back(quality.glassBoundaryLimit);
    AppendFloat(key, quality.maxTraceDistance);
    key.push_back(quality.reflectionResolutionDivisor);
    key.push_back(quality.glassStochastic ? 1u : 0u);
    key.push_back(reflection.resolutionDivisor);
    key.push_back(extent.traceWidth);
    key.push_back(extent.traceHeight);
}
/// カメラの姿勢 (位置と回転) だけのキーを作る。姿勢の変化だけは履歴を捨てずに済ませるために別に持つ。
/// @param[in] camera 現在のカメラ。
/// @return 位置と回転を並べたキー。
std::vector<uint32_t> MakeCameraPoseKey(const Camera& camera)
{
    std::vector<uint32_t> cameraKey;
    for (float value : {camera.m_position.x, camera.m_position.y, camera.m_position.z,
        camera.m_rotation.x, camera.m_rotation.y, camera.m_rotation.z, camera.m_rotation.w}) {
        AppendFloat(cameraKey, value);
    }
    return cameraKey;
}
/// 環境 (キューブ・IBL・定数環境) の内容をキーへ足し、版が分からない入力があれば knownContent を下ろす。
/// @param[in,out] key 内容キー。
/// @param[in,out] context 描画文脈。IBL の公開記録を参照する。
/// @param[in] view ビュー資源。
/// @param[in] reflection 反射のビュー別資源。
/// @param[in,out] knownContent 内容が検証できなければ false にする。
void AppendEnvironmentKey(std::vector<uint32_t>& key, RenderViewInputs& context, const RenderViewResources& view,
    const RayReflectionViewResources& reflection, bool& knownContent)
{
    auto& resources = context.resources;
    AppendTexture(key, reflection.environment, resources, knownContent);
    const bool rasterEnvironmentUsed = !reflection.environment.IsValid()
        && !reflection.constantEnvironmentKnown;
    const bool iblBound = resources.Get(ReadPart<RenderViewResources>(context).advancedGraphicsCB)
        && resources.Get(context.iblIrradiance) && resources.Get(context.iblPrefilter)
        && resources.Get(ReadPart<SkyResources>(context).iblBrdfLut);
    if (rasterEnvironmentUsed && iblBound && !view.advancedGraphicsSnapshotValid) {
        knownContent = false;
    }
    const bool iblUsed = rasterEnvironmentUsed && iblBound
        && view.advancedGraphicsSnapshotValid && view.advancedGraphicsSnapshot.iblIntensity > 0;
    key.push_back(rasterEnvironmentUsed ? 1u : 0u);
    key.push_back(iblUsed ? 1u : 0u);
    if (iblUsed) {
        AppendTexture(key, context.iblIrradiance, resources, knownContent, &context.iblIrradiancePublication);
        AppendTexture(key, context.iblPrefilter, resources, knownContent, &context.iblPrefilterPublication);
        AppendTexture(key, ReadPart<SkyResources>(context).iblBrdfLut, resources, knownContent);
        for (float value : {view.advancedGraphicsSnapshot.iblIntensity, view.advancedGraphicsSnapshot.iblDiffuseScale,
            view.advancedGraphicsSnapshot.iblSpecularScale}) {
            AppendFloat(key, value);
        }
        key.push_back(static_cast<uint32_t>(view.advancedGraphicsSnapshot.iblMaxMipLevel));
    } else if (rasterEnvironmentUsed) {
        for (float value : {context.Lighting().lightData.ambientColor.x, context.Lighting().lightData.ambientColor.y,
            context.Lighting().lightData.ambientColor.z}) {
            AppendFloat(key, value);
        }
    }
    key.push_back(reflection.constantEnvironmentKnown ? 1u : 0u);
    for (float value : {reflection.constantEnvironmentRadiance.x, reflection.constantEnvironmentRadiance.y,
        reflection.constantEnvironmentRadiance.z}) {
        AppendFloat(key, value);
    }
}
/// 拡散間接光 (放射照度・ライトプローブ) の内容をキーへ足し、版が分からない入力があれば knownContent を下ろす。
/// @param[in,out] key 内容キー。
/// @param[in,out] context 描画文脈。
/// @param[in] view ビュー資源。
/// @param[in] reflection 反射のビュー別資源。
/// @param[in,out] knownContent 内容が検証できなければ false にする。
void AppendDiffuseIndirectKey(std::vector<uint32_t>& key, RenderViewInputs& context, const RenderViewResources& view,
    const RayReflectionViewResources& reflection, bool& knownContent)
{
    auto& resources = context.resources;
    const bool diffuseIndirect = reflection.diffuseIndirectEnabled;
    key.push_back(diffuseIndirect ? 1u : 0u);
    if (!diffuseIndirect) {
        return;
    }
    if (!view.advancedGraphicsSnapshotValid || !resources.Get(ReadPart<RenderViewResources>(context).advancedGraphicsCB)
        || !resources.Get(context.iblIrradiance)) {
        knownContent = false;
    }
    AppendTexture(key, context.iblIrradiance, resources, knownContent, &context.iblIrradiancePublication);
    AppendFloat(key, view.advancedGraphicsSnapshot.iblIntensity);
    AppendFloat(key, view.advancedGraphicsSnapshot.iblDiffuseScale);
    for (uint32_t slot = 0; slot < 2; ++slot) {
        const auto& probe = view.advancedGraphicsSnapshot.probeVolumes[slot];
        const bool active = probe.intensity > 0;
        key.push_back(active ? 1u : 0u);
        if (!active) {
            continue;
        }
        if (!resources.Get(context.lightProbeSH[slot])) {
            knownContent = false;
        }
        AppendTexture(key, context.lightProbeSH[slot], resources, knownContent);
        for (float value : {probe.boxMin.x, probe.boxMin.y, probe.boxMin.z, probe.intensity,
            probe.invSize.x, probe.invSize.y, probe.invSize.z, probe.fade, probe.normalBias}) {
            AppendFloat(key, value);
        }
        for (uint32_t count : probe.grid) {
            key.push_back(count);
        }
    }
}
/// CPU 側の再構成定数を現在のカメラ・品質・履歴判定から埋める。
/// @param[in,out] state 再構成のビュー別資源。constantsData へ書く。
/// @param[in] context 描画文脈。
/// @param[in] reflection 反射のビュー別資源。
/// @param[in] input カメラ基底・解像度・履歴判定の結果。
/// @param[in] hasGBuffer 現フレームの GBuffer が使えるか。
void FillReconstructionConstants(RayReflectionReconstructionViewResources& state, const RenderViewInputs& context,
    const RayReflectionViewResources& reflection, const ReconstructionConstantsInput& input, bool hasGBuffer)
{
    const auto& quality = context.settings.hybridQuality;
    const auto& basis = input.basis;
    auto& constants = state.constantsData;
    constants = {};
    constants.cameraPosition = basis.cameraPosition;
    constants.cameraPosition.w = static_cast<float>(basis.orthographic);
    constants.cameraRight = basis.cameraRight;
    constants.cameraUp = basis.cameraUp;
    constants.cameraForward = basis.cameraForward;
    constants.width = context.width;
    constants.height = context.height;
    constants.traceWidth = input.extent.traceWidth;
    constants.traceHeight = input.extent.traceHeight;
    constants.resolutionDivisor = reflection.resolutionDivisor;
    constants.resetHistory = input.reset ? 1u : 0u;
    constants.temporalAllowed = input.knownContent ? 1u : 0u;
    constants.historyLimit = quality.historyLimit;
    constants.spatialRadius = quality.spatialRadius;
    constants.previousCameraPosition = state.committedCamera.cameraPosition;
    constants.previousCameraRight = state.committedCamera.cameraRight;
    constants.previousCameraUp = state.committedCamera.cameraUp;
    constants.previousCameraForward = state.committedCamera.cameraForward;
    constants.constantEnvironmentRadiance = {reflection.constantEnvironmentRadiance.x,
        reflection.constantEnvironmentRadiance.y, reflection.constantEnvironmentRadiance.z,
        reflection.constantEnvironmentKnown ? 1.0f : 0.0f};
    constants.nearDistance = context.camera.m_near;
    constants.farDistance = context.camera.m_far;
    constants.cameraMotion = input.cameraMotion ? 1u : 0u;
    constants.previousJitterX = state.previousJitterX;
    constants.previousJitterY = state.previousJitterY;
    constants.currentJitterX = context.taaJitterNdcX;
    constants.currentJitterY = context.taaJitterNdcY;
    constants.hasGBuffer = hasGBuffer ? 1u : 0u;
}
/// 再構成の作業領域 (面・履歴・半解像度) の大きさが品質設定の上限に収まるかを返す。
bool IsWorkingSetWithinBudget(const HybridQualitySettings& quality, uint64_t pixelCount, const ReconstructionExtent& extent)
{
    // This is logical live reconstruction storage, not a claim about driver heaps or fence-retired allocations.
    constexpr uint64_t bytesPerPixel = 2 * sizeof(RayReflectionSurface) + 2 * sizeof(RayReflectionHistoryRecord) + 8;
    const uint64_t workingSetBytes = pixelCount * bytesPerPixel + (extent.halfResolution ? extent.tracePixelCount * 8 : 0);
    return IsHybridQualityValid(quality) && workingSetBytes <= static_cast<uint64_t>(quality.maxHistoryMiB) * 1024 * 1024;
}
/// 再構成のシェーダーを (未読み込みなら) 読み込み、使える状態かを返す。
bool EnsureReconstructionShader(ResourceManager& resources, RayTracingSharedState& rayShared)
{
    if (!resources.Get(rayShared.reflectionReconstructionShader)) {
        rayShared.reflectionReconstructionShader = resources.Shaders().Load("Assets/Shaders/RayTracing/RayReflectionReconstruction.cs.hlsl");
    }
    return resources.Get(rayShared.reflectionReconstructionShader);
}
} /// @note anonymous namespace

bool PrepareRayReflectionReconstruction(RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared)
{
    auto& rayView = RayTracingView(view);
    auto& rayShared = RayTracingShared(shared);
    auto& state = rayView.reflection.reconstruction;
    auto& resources = context.resources;
    state.prepared = state.rawSucceeded = state.temporalSucceeded = false;
    context.externalReflectionReconstructionPrepared = false;
    const auto reject = [&]() { state.historyValid = false; return false; };
    if (!context.experimentalFeaturesEnabled || IsReconstructionPassDisabled(context)) {
        return reject();
    }
    const uint64_t pixelCount = static_cast<uint64_t>(context.width) * context.height;
    if (!pixelCount || pixelCount > std::numeric_limits<uint32_t>::max()) {
        return reject();
    }
    const auto& quality = context.settings.hybridQuality;
    const auto extent = MakeReconstructionExtent(context, rayView.reflection.resolutionDivisor);
    if (!IsWorkingSetWithinBudget(quality, pixelCount, extent)) {
        ReleaseReconstructionStorage(resources, state);
        state.width = state.height = state.surfaceReadIndex = 0;
        return reject();
    }
    // Half RAW cannot be expanded without current-frame GBuffer material/normal checks for every Scene pixel.
    if (extent.halfResolution && !resources.Get(view.gbuffer)) {
        return reject();
    }
    if (!EnsureReconstructionShader(resources, rayShared)) {
        return reject();
    }
    const bool resize = state.width != context.width || state.height != context.height;
    if (resize || !IsReconstructionStorageReady(resources, state, pixelCount)) {
        RecreateReconstructionStorage(context, state, pixelCount);
    }
    const auto* currentConstants = resources.Get(state.constants);
    if (!currentConstants || currentConstants->GetSize() < sizeof(RayReflectionReconstructionConstants)) {
        resources.Release(state.constants);
        state.constants = resources.Buffers().CreateConstant(sizeof(RayReflectionReconstructionConstants));
    }
    if (!IsReconstructionStorageBound(resources, state, pixelCount)) {
        return reject();
    }
    ReconstructionConstantsInput input;
    if (!MakeRayDebugCameraConstants(context.camera, input.basis)) {
        return reject();
    }
    input.extent = extent;
    std::vector<uint32_t> key;
    AppendSceneAndQualityKey(key, context, rayView.reflection, extent);
    std::vector<uint32_t> cameraKey = MakeCameraPoseKey(context.camera);
    // Object/geometry/light/optical changes remain exact whole-history resets; camera pose alone may use proven terminal correspondence.
    bool knownContent = true;
    AppendEnvironmentKey(key, context, view, rayView.reflection, knownContent);
    AppendDiffuseIndirectKey(key, context, view, rayView.reflection, knownContent);
    // GI consumes irradiance/probes independently of the actual environment; unversioned writable providers reject history unless an immutable publication proves their content.
    const bool uninterrupted = context.frameStamp > state.lastFrameStamp && context.frameStamp - state.lastFrameStamp == 1;
    input.cameraMotion = state.cameraKey != cameraKey;
    const bool cameraCut = state.historyValid && input.cameraMotion
        && math::Vector3::Dot(input.basis.cameraForward.XYZ(), state.committedCamera.cameraForward.XYZ()) <= 0;
    input.reset = !state.historyValid || !uninterrupted || state.contentKey != key || !knownContent || cameraCut;
    input.knownContent = knownContent;
    state.contentKey = std::move(key);
    state.cameraKey = std::move(cameraKey);
    FillReconstructionConstants(state, context, rayView.reflection, input, resources.Get(view.gbuffer) != nullptr);
    state.prepared = true;
    context.externalReflectionReconstructionPrepared = true;
    return true;
}
} // namespace fbzz::renderer
