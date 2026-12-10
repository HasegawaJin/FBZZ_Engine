/// @file    RayProjectScene.cpp
/// @brief   プロジェクト (ゲーム側) が使うレイクエリ用のシーン資源の準備・登録・コンピュート呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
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
    if (context.settings.modeRequest.mode != RenderMode::RASTER || IsRayDebugView(context.settings.plan.viewMode)) {
        return true;
    }
    if (!context.settings.plan.projectRayQueryInputs) {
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


} // namespace fbzz::renderer
