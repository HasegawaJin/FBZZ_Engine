/// @file    RayProjectScene.cpp
/// @brief   プロジェクト (ゲーム側) が使うレイクエリ用のシーン資源の準備・登録・コンピュート呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/RayTracing/RayProjectScene.hpp>
#include <Graphics/Features/RayTracing/RayDebugPipeline.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <algorithm>
#include <cstddef>
#include "RayGraphDeclarations.hpp"

namespace fbzz::renderer {

namespace {
/// @name プロジェクトのレイ照会がグラフへ申告する資源 (ビューのレイ追跡の資源とは別の名前で、同じグラフに並んでも重ならない)
constexpr GraphAccelId PROJECT_TLAS{"ProjectRayTLAS"}; ///< 照会用の最上位加速構造。
constexpr GraphStructuredBufferId PROJECT_HIT_RECORDS{"ProjectRayHitRecords"}; ///< 照会用のヒット表。
constexpr GraphStructuredBufferId PROJECT_MATERIALS{"ProjectRaySurfaceMaterials"}; ///< 照会用の表面材質表。
constexpr GraphResourceSeries<BufferTag> PROJECT_BUFFERS{"ProjectRayBuffer"}; ///< 表が bindless で読むバッファ。番号は RaySceneGpu::readBuffers の添字。
constexpr GraphResourceSeries<TextureTag> PROJECT_TEXTURES{"ProjectRayTexture"}; ///< 材質が bindless で読むテクスチャ。番号は RaySceneGpu::readTextures の添字。
}

bool NeedsRaySceneInputs(bool experimentalFeaturesEnabled, const RenderModeRequest& modeRequest,
    const RenderPlanSettings& plan, const GraphicsCapabilities& capabilities)
{
    // 実験機能の許可が無いセッションでは、レイ用の入力を一切集めない。
    if (!experimentalFeaturesEnabled) {
        return false;
    }
    // RASTER 以外の描画方式と交差診断の表示は、レイがシーンを読むので必ず集める。
    if (modeRequest.mode != RenderMode::RASTER || IsRayDebugView(plan.viewMode)) {
        return true;
    }
    // プロジェクトのレイ照会は、要求があり、RayQuery と bindless が使えるデバイスでだけ集める。
    if (!plan.projectRayQueryInputs) {
        return false;
    }
    return capabilities.inlineRayQuery && capabilities.bindless;
}

ProjectRayQueryScene PrepareProjectRayQueryScene(RayTracingScene& rayScene, const RaySceneDevice& device,
    const RenderInputs* scene, uint32_t layerMask, bool requested)
{
    // プロジェクト (ゲーム側) のパスがレイ照会に使う TLAS と表を準備する。ビューのカメラや寸法は読まない。
    ProjectRayQueryScene result;
    if (!requested) {
        return result;
    }
    if (!device.capabilities.inlineRayQuery || !device.capabilities.bindless) {
        result.status = ProjectRayQueryStatus::UNSUPPORTED;
        return result;
    }
    if (!device.experimentalFeaturesEnabled) {
        result.status = ProjectRayQueryStatus::DISABLED;
        return result;
    }
    result.status = ProjectRayQueryStatus::PREPARATION_FAILED;
    if (!scene) {
        return result;
    }

    // レイヤーだけで対象を絞り、主カメラの視錐台や遮蔽による絞り込みは適用しない。
    // 集合と TLAS はフレーム × レイヤー集合ごとに 1 回だけ作り、エンジンの効果とは別の用途 (PROJECT) として持つ。
    const RaySceneRequest request{layerMask, RaySceneRule::SOLID_DIELECTRICS, RaySceneUse::PROJECT};
    const auto& raySet = rayScene.FrameScene(device, *scene, request);
    result.gpu = rayScene.FrameGpu(device, *scene, request);
    if (result.gpu.ready) {
        result.status = ProjectRayQueryStatus::READY;
        // シェーダーは頂点の位置を標準の頂点形式の位置で読むので、それ以外の頂点形式は被覆に数えない。
        const bool readableVertices = std::all_of(raySet.geometries.begin(), raySet.geometries.end(),
            [](const RaySceneGeometry& geometry) {
                return geometry.key.vertexStride == sizeof(Vertex) && geometry.key.positionOffset == offsetof(Vertex, position);
            });
        result.coverageComplete = raySet.diagnostics.empty() && raySet.surfaceDiagnostics.empty() && readableVertices;
    }
    return result;
}

void ProjectRayQueryScene::DeclareResources(RenderPipeline& pipeline, ResourceManager& resources) const
{
    if (status != ProjectRayQueryStatus::READY || gpu.instanceCount == 0) {
        return;
    }
    auto& rayScene = resources.Lifetime().AcquireOwnedSystem<RayTracingScene>();
    ImportRayScene(pipeline, rayScene, resources, gpu, {PROJECT_TLAS, PROJECT_HIT_RECORDS, PROJECT_MATERIALS, PROJECT_BUFFERS});
    auto imported = MakeImportedDesc();
    for (size_t index = 0; index < gpu.readTextures.size(); ++index) {
        const auto* texture = resources.Get(gpu.readTextures[index]);
        imported.width = texture ? texture->GetWidth() : 0;
        imported.height = texture ? texture->GetHeight() : 0;
        pipeline.DeclareTexture(PROJECT_TEXTURES.At(index), gpu.readTextures[index], imported);
    }
}

void ProjectRayQueryScene::DeclareReads(PassBuilder& builder) const
{
    if (status != ProjectRayQueryStatus::READY || gpu.instanceCount == 0) {
        return;
    }
    using Purpose = PassBuilder::Purpose;
    builder.Read(PROJECT_TLAS, Purpose::TRACE_READ);
    builder.Read(PROJECT_HIT_RECORDS, Purpose::SHADER_READ);
    builder.Read(PROJECT_MATERIALS, Purpose::SHADER_READ);
    for (size_t index = 0; index < gpu.readBuffers.size(); ++index) {
        builder.Read(PROJECT_BUFFERS.At(index), Purpose::SHADER_READ);
    }
    for (size_t index = 0; index < gpu.readTextures.size(); ++index) {
        builder.Read(PROJECT_TEXTURES.At(index), Purpose::SHADER_READ);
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
        if (resources.Buffer(PROJECT_BUFFERS.At(index)) != gpu.readBuffers[index]) {
            return false;
        }
    }
    for (size_t index = 0; index < gpu.readTextures.size(); ++index) {
        if (resources.Texture(PROJECT_TEXTURES.At(index)) != gpu.readTextures[index]) {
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
