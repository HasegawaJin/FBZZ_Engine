/// @file    GeometryPassHelpers.cpp
/// @brief   Graphics の共通 PSO・定数バッファとビュー単位の遮蔽準備。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/Geometry/MeshOcclusionResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Effects/RibbonGeometry.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include "GeometryPipelineRequests.hpp"
#include "RenderScenePassHelpers.hpp"
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
namespace fbzz::renderer {
namespace {
std::array<uint32_t, 96> CaptureOcclusionView(const RenderPassContext& ctx)
{
    std::array<uint32_t, 96> result{};
    size_t offset = 0;
    const auto put = [&](float value) { result[offset++] = std::bit_cast<uint32_t>(value); };
    const auto& camera = ctx.camera;
    for (float value : {camera.m_position.x, camera.m_position.y, camera.m_position.z,
        camera.m_rotation.x, camera.m_rotation.y, camera.m_rotation.z, camera.m_rotation.w,
        camera.m_fovY, camera.m_aspect, camera.m_near, camera.m_far, camera.m_orthoHeight,
        ctx.taaJitterNdcX, ctx.taaJitterNdcY, ctx.cullingBoundsPadding, ctx.cullMaxDistance,
        ctx.smallObjectScreenHeight, ctx.cullProjScaleY,
        ctx.cullCameraForward.x, ctx.cullCameraForward.y, ctx.cullCameraForward.z}) {
        put(value);
    }
    for (float distance : ctx.cullLayerDistances) {
        put(distance);
    }
    if (ctx.cameraFrustum) {
        for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
            const auto plane = ctx.cameraFrustum->GetPlane(index);
            put(plane.normal.x);
            put(plane.normal.y);
            put(plane.normal.z);
            put(plane.distance);
        }
    } else {
        offset += math::Frustum::PLANE_COUNT * 4;
    }
    result[offset++] = ctx.cullingMask;
    result[offset++] = ctx.width;
    result[offset++] = ctx.height;
    result[offset++] = static_cast<uint32_t>(camera.m_projection);
    result[offset++] = static_cast<uint32_t>(ctx.settings.pipeline);
    result[offset++] = static_cast<uint32_t>(ctx.settings.geometryDrawMode);
    result[offset++] = static_cast<uint32_t>(ctx.settings.rasterGeometryMode);
    result[offset++] = static_cast<uint32_t>(ctx.settings.viewMode);
    result[offset++] = static_cast<uint32_t>(ctx.frustumCullingEnabled)
        | (static_cast<uint32_t>(ctx.occlusionCullingEnabled) << 1)
        | (static_cast<uint32_t>(ctx.hasLayerCullDistances) << 2)
        | (static_cast<uint32_t>(ctx.cullDistanceSpherical) << 3)
        | (static_cast<uint32_t>(ctx.cullOrthographic) << 4)
        | (static_cast<uint32_t>(ctx.isDeferred) << 5)
        | (static_cast<uint32_t>(ctx.cameraFrustum != nullptr) << 6)
        | (static_cast<uint32_t>(ctx.waterMediumPlanned) << 7);
    return result;
}

struct MeshOcclusionCandidate {
    math::Vector4 bounds;  ///< ワールド空間の境界球 (xyz=中心、w=半径)。
    uint32_t indexCount;  ///< メッシュのインデックス数。
    uint32_t padding[3]{};  ///< GPU 構造体の 16 バイト境界へ合わせる詰め物。
};
static_assert(sizeof(MeshOcclusionCandidate) == 32);

struct MeshOcclusionView {
    math::Matrix4 viewProjection;  ///< オクルージョン判定に使うビュー射影行列。
    uint32_t width, height, candidateCount, padding = 0;  ///< 深度バッファの幅・高さ [px]、候補数と詰め物。
};
static_assert(sizeof(MeshOcclusionView) == 80);

const RenderMaterial* MeshOcclusionMaterial(const RenderPassContext& ctx, const RenderMeshItem& item)
{
    const auto route = ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred);
    if (route != GeometryRoute::GBuffer && route != GeometryRoute::ForwardOpaque) {
        return nullptr;
    }
    const auto& material = item.material;
    if (!HasColorGeometry(item) || !item.Geometry().indexCount) {
        return nullptr;
    }

    // 遮蔽用の深度を通常の不透明描画と同じ標準シェーダーで作れる材質に限る。
    const bool standardOpaqueMaterial = material.valid && IsOpaqueBlend(material.capabilities.blend)
        && material.shaderCapabilities.vertex == ShaderVertexContract::STANDARD_SURFACE
        && material.shaderCapabilities.HasStandardGeometry();
    if (!standardOpaqueMaterial) {
        return nullptr;
    }
    const bool hasDepthBias = material.depthBias != 0 || material.depthBiasSlope != 0.0f;
    if (hasDepthBias) {
        return nullptr;
    }
    return &material;
}

bool UsesClusteredDepth(const RenderPassContext& ctx, const RenderObject& object, const RenderMeshItem& item)
{
    return ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && ctx.frustumCullingEnabled
        && ctx.isDeferred && ctx.info.SupportsMeshShaders()
        && ResolveGeometryRoute(item.material.capabilities, true) == GeometryRoute::GBuffer
        && CanUseGBufferClusterLod(object, item);
}

constexpr size_t MESH_OCCLUDER_TRIANGLE_BUDGET = 100000;

struct OccluderMeshScratch {
    std::vector<Vertex> vertices; ///< 通常描画用の頂点バッファからコピーしたローカル頂点。
    std::vector<uint32_t> indices; ///< 通常描画用のインデックスバッファからコピーした三角形の添字。
    std::vector<math::Vector3> worldPositions; ///< この遮蔽物のワールド空間へ変換した頂点 [m]。
    float projectionScaleY = 0.0f; ///< 現在の射影行列がビュー空間の Y に掛ける係数の絶対値。
    size_t remainingTriangles = MESH_OCCLUDER_TRIANGLE_BUDGET; ///< このビューで通常メッシュから検査できる残り三角形数。
};

/// @note 作成時の不変バッファだけを使い、別版の境界で更新済み頂点を採用しない。
bool HasInitialOccluderBuffers(ResourceManager& resources, const RenderMeshItem& item)
{
    BufferResourceMetadata vertexMetadata{};
    BufferResourceMetadata indexMetadata{};
    if (!resources.Buffers().GetMetadata(item.Geometry().vertexBuffer, vertexMetadata)
        || !resources.Buffers().GetMetadata(item.Geometry().indexBuffer, indexMetadata)) {
        return false;
    }
    const bool readableVertices = vertexMetadata.live && vertexMetadata.cpuReadable && !vertexMetadata.gpuWritable
        && !vertexMetadata.indexBuffer && vertexMetadata.contentVersion == 1
        && vertexMetadata.stride == sizeof(Vertex)
        && vertexMetadata.sizeBytes >= size_t{item.Geometry().vertexCount} * sizeof(Vertex);
    const bool readableIndices = indexMetadata.live && indexMetadata.cpuReadable && !indexMetadata.gpuWritable
        && indexMetadata.indexBuffer && indexMetadata.contentVersion == 1
        && indexMetadata.sizeBytes >= size_t{item.Geometry().indexCount} * sizeof(uint32_t);
    return readableVertices && readableIndices;
}

/// @brief 開いた不透明メッシュから、通常描画と同じ頂点列・添字を取り出す。
/// @param[in,out] resources 描画用バッファの所有者。読み取り前後の内容版を照合する。
/// @param[in] item 通常描画が参照する資源と描画個数。
/// @param[in,out] scratch このビューで再利用する配列と三角形予算。
/// @return 実描画と同じ読み取り可能な形状を取得できたときだけ true。
bool ReadOccluderMesh(ResourceManager& resources, const RenderMeshItem& item, OccluderMeshScratch& scratch)
{
    const size_t triangleCount = item.Geometry().indexCount / 3;
    if (triangleCount == 0 || item.Geometry().indexCount % 3 != 0 || triangleCount > scratch.remainingTriangles
        || item.Geometry().vertexCount > item.Geometry().indexCount || item.Geometry().vertexStride != sizeof(Vertex) || item.Geometry().vertexPositionOffset != 0
        || !HasInitialOccluderBuffers(resources, item)) {
        return false;
    }
    // 読み取り失敗を含め、ビュー全体で調べるバッファ量が予算を超えないようにする。
    scratch.remainingTriangles -= triangleCount;
    scratch.vertices.resize(item.Geometry().vertexCount);
    scratch.indices.resize(item.Geometry().indexCount);
    const auto* vertices = resources.Get(item.Geometry().vertexBuffer);
    if (!vertices || !vertices->CopyData(0, scratch.vertices.size() * sizeof(Vertex), scratch.vertices.data())) {
        return false;
    }
    const auto* indices = resources.Get(item.Geometry().indexBuffer);
    if (!indices || !indices->CopyData(0, scratch.indices.size() * sizeof(uint32_t), scratch.indices.data())) {
        return false;
    }
    return HasInitialOccluderBuffers(resources, item);
}

/// @brief 内接球のない静的メッシュから、CPU の色パスが描く面の深度を登録する。
void RasterMeshOccluder(RenderPassContext& ctx, const RenderObject& object, const RenderMeshItem& item,
    const WorldBounds& bounds, ResourceHandle<ShaderTag> shader, OccluderMeshScratch& scratch)
{
    auto* const culler = ctx.occlusionCuller;
    if (!culler || ctx.settings.geometryDrawMode != GeometryDrawMode::CPU || object.waterfallFarIndexStart != 0) {
        return;
    }
    if (!std::isfinite(bounds.radius) || bounds.radius <= 0) {
        return;
    }
    const auto& lastWorldRow = object.world.m[3];
    const bool affineWorld = lastWorldRow[0] == 0 && lastWorldRow[1] == 0 && lastWorldRow[2] == 0 && lastWorldRow[3] == 1;
    if (!affineWorld) {
        return;
    }

    // ごく小さい投影はセルを十分に埋めにくいため、大きい遮蔽物へ三角形予算を使う。
    const float viewDepth = math::Vector3::Dot(bounds.center - ctx.camera.m_position, ctx.cullCameraForward);
    const float nearestDepth = IsOrthographicProjection(ctx.camera.m_projection)
        ? 1.0f : std::max(viewDepth - bounds.radius, ctx.camera.m_near);
    constexpr float MIN_OCCLUDER_CELLS = 8.0f;
    const float diameter = bounds.radius * scratch.projectionScaleY * OcclusionCuller::kHeight / nearestDepth;
    if (!std::isfinite(diameter) || diameter < MIN_OCCLUDER_CELLS) {
        return;
    }

    // 資源の解決中に別ビューが同じ遮蔽器を初期化した場合、そこへ書き込まない。
    const uint64_t depthResetCount = culler->GetDepthResetCount();
    if (!ctx.resources.Get(shader) || !ReadOccluderMesh(ctx.resources, item, scratch)) {
        return;
    }
    if (ctx.occlusionCuller != culler || culler->GetDepthResetCount() != depthResetCount) {
        return;
    }

    scratch.worldPositions.resize(scratch.vertices.size());
    std::transform(scratch.vertices.begin(), scratch.vertices.end(), scratch.worldPositions.begin(),
        [&](const Vertex& vertex) { return (object.world * math::Vector4{vertex.position, 1.0f}).XYZ(); });
    culler->RasterIndexedTriangles(scratch.worldPositions, scratch.indices, item.material.doubleSided);
}
} // namespace

bool SupportsViewGpuOcclusion(const RenderPassContext& ctx)
{
    const auto mode = ctx.settings.geometryDrawMode;
    return ctx.occlusionCullingEnabled && ctx.occlusionCuller && !ctx.settings.IsWireframe()
        && ctx.width != 0 && ctx.height != 0 && ctx.renderInputs && ctx.info.SupportsIndirectDraw()
        && (mode == GeometryDrawMode::GPU_INDIRECT || mode == GeometryDrawMode::MESH_SHADER)
        && (!ctx.renderInputs->items.empty() || HasTerrainHiZInstanceCandidates(ctx));
}

bool IsViewOcclusionCurrent(const RenderPassContext& ctx)
{
    const auto& prepared = ctx.occlusionPreparedScene;
    if (!ctx.occlusionCullingEnabled || !ctx.occlusionCuller || !prepared || !ctx.renderInputs) {
        return false;
    }

    // 初期化し直した遮蔽判定器や別のスナップショットの深度を再利用できないようにする。
    const bool sameCuller = ctx.occlusionPreparedCuller == ctx.occlusionCuller
        && ctx.occlusionPreparedCullerVersion == ctx.occlusionCuller->GetDepthResetCount();
    if (!sameCuller) {
        return false;
    }
    const bool sameSnapshotOwner = prepared.get() == ctx.renderInputs.get()
        && !prepared.owner_before(ctx.renderInputs) && !ctx.renderInputs.owner_before(prepared);
    if (!sameSnapshotOwner) {
        return false;
    }
    const bool sameSnapshotVersion = ctx.renderInputs->snapshotSerial == ctx.occlusionPreparedSerial
        && ctx.renderInputs->sceneGeneration == ctx.occlusionPreparedSceneGeneration
        && ctx.renderInputs->frameStamp == ctx.occlusionPreparedFrame;
    if (!sameSnapshotVersion) {
        return false;
    }
    const bool sameResourceFrame = ctx.occlusionPreparedResourceEpoch.IsCurrent(ctx.resources)
        && ctx.resources.Lifetime().FrameStamp() == ctx.occlusionPreparedResourceFrame;
    if (!sameResourceFrame || CaptureOcclusionView(ctx) != ctx.occlusionPreparedView) {
        return false;
    }

    // 実際に描画される遮蔽面はパス設定にも依存するため、同じ順序で設定を比較する。
    if (ctx.settings.passOverrides.size() != ctx.occlusionPreparedPassOverrides.size()) {
        return false;
    }
    for (size_t index = 0; index < ctx.settings.passOverrides.size(); ++index) {
        const auto& current = ctx.settings.passOverrides[index];
        const auto& prior = ctx.occlusionPreparedPassOverrides[index];
        if (current.name != prior.name || current.enabled != prior.enabled
            || current.allowCulling != prior.allowCulling || current.extraReads != prior.extraReads) {
            return false;
        }
    }
    return true;
}

bool IsViewOccluded(const RenderPassContext& ctx, const math::Vector3& center, float radius)
{
    return IsViewOcclusionCurrent(ctx)
        && !ctx.occlusionCuller->TestAndRaster(center, radius);
}

bool IsViewAabbOccluded(const RenderPassContext& ctx, const math::Matrix4& world,
    const math::Vector3& low, const math::Vector3& high, float worldMargin)
{
    if (!IsViewOcclusionCurrent(ctx)) {
        return false;
    }
    if (low.x > high.x || low.y > high.y || low.z > high.z) {
        return false;
    }
    const auto center = world * math::Vector4{(low + high) * 0.5f, 1};
    const auto local = (high - low) * 0.5f;
    const auto extent = [&](int r) {
        return std::abs(world.m[r][0]) * local.x + std::abs(world.m[r][1]) * local.y + std::abs(world.m[r][2]) * local.z;
    };
    const float padding = std::max(worldMargin, 0.0f) + std::max(ctx.cullingBoundsPadding, 0.0f);
    const math::Vector3 extents{extent(0) + padding, extent(1) + padding, extent(2) + padding};
    const math::Vector3 origin{center.x, center.y, center.z};
    return !ctx.occlusionCuller->TestAabb(origin - extents, origin + extents);
}

bool DrawOpaqueOccluderDepth(RenderPassContext& ctx)
{
    const auto scene = ctx.renderInputs;
    if (!scene || scene->items.empty() || !IsViewOcclusionCurrent(ctx)) {
        return false;
    }
    auto& resources = ctx.resources;
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    if (!resources.Get(occlusion.opaqueOccluderDepthShader)) {
        occlusion.opaqueOccluderDepthShader = resources.Shaders().Load("Assets/Shaders/Pipeline/OpaqueOccluderDepth.hlsl");
    }
    if (ctx.isDeferred && !resources.Get(occlusion.opaqueOccluderMaterialCB)) {
        occlusion.opaqueOccluderMaterialCB = resources.Buffers().CreateConstant(96);
    }
    if (!resources.Get(occlusion.opaqueOccluderDepthShader) || !resources.Get(ctx.handles.frameCB)
        || !resources.Get(ctx.handles.objectCB)
        || (ctx.isDeferred && (!resources.Get(ctx.handles.gbufferShader)
            || !resources.Get(occlusion.opaqueOccluderMaterialCB)))) {
        return false;
    }

    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    resources.Update(ctx.handles.frameCB, &frame, sizeof(frame));
    auto& occluderItems = ctx.Res().Blackboard(bbkey::OCCLUDER_ITEMS);
    occluderItems.assign(scene->items.size(), false);
    bool submitted = false;
    for (const auto& object : scene->Objects()) {
        if (!object.colorEligible || object.skinned || object.waterfallFarIndexStart || !MatchesView(ctx, object)
            || object.lodDither != 0.0f || object.leafWindBoundsPadding != 0.0f) {
            continue;
        }
        if (!object.itemCount || object.firstItem >= scene->items.size()
            || object.itemCount > scene->items.size() - object.firstItem) {
            continue;
        }
        const auto bounds = RenderBounds(ctx, object);
        const auto clip = frame.viewProjection * math::Vector4{bounds.center, 1.0f};
        // Approximate diameter in pixels limits depth-only work to substantial occluders.
        constexpr float MIN_OCCLUDER_PIXELS = 64.0f;
        const float diameter = bounds.radius * std::abs(frame.projection.m[1][1]) * static_cast<float>(ctx.height) / clip.w;
        if (clip.w <= 0.0f || !std::isfinite(diameter) || diameter < MIN_OCCLUDER_PIXELS
            || EvaluateVisibility(CullingView(ctx), {bounds.center, bounds.radius, DrawDistance(ctx, object)})
                != VisibilityResult::VISIBLE
            || IsViewOccluded(ctx, bounds.center, bounds.radius)) {
            continue;
        }
        const auto& first = scene->items[object.firstItem];
        if (!HasColorGeometry(first) || (ctx.isDeferred
            && ResolveGeometryRoute(first.material.capabilities, true) != GeometryRoute::GBuffer)) {
            continue;
        }
        const auto constants = ObjectConstants(object);
        resources.Update(ctx.handles.objectCB, &constants, sizeof(constants));
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene->items[index];
            const auto* material = MeshOcclusionMaterial(ctx, item);
            if (!material || UsesClusteredDepth(ctx, object, item) || !material->shaderCapabilities.SupportsGBuffer()
                || (ctx.isDeferred && ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer)
                || !resources.Get(item.Geometry().vertexBuffer) || !resources.Get(item.Geometry().indexBuffer)) {
                continue;
            }
            float wind;
            std::memcpy(&wind, material->gbufferParams.data() + 68, sizeof(wind));
            if (wind != 0.0f) {
                continue;
            }
            uint32_t textureMask;
            std::memcpy(&textureMask, material->gbufferParams.data() + 80, sizeof(textureMask));
            if ((textureMask & (1u << srv::ALBEDO)) != 0 && !resources.Get(material->textures[srv::ALBEDO])) {
                continue;
            }
            DrawCall draw;
            draw.vertexBuffer = item.Geometry().vertexBuffer;
            draw.indexBuffer = item.Geometry().indexBuffer;
            draw.indexCount = item.Geometry().indexCount;
            draw.vertexCount = item.Geometry().vertexCount;
            draw.shader = occlusion.opaqueOccluderDepthShader;
            draw.pipelineState = MaterialPipeline(ctx, item.material);
            draw.constantBuffers[cb::CAMERA] = ctx.handles.frameCB;
            draw.constantBuffers[cb::OBJECT] = ctx.handles.objectCB;
            draw.textures[srv::ALBEDO] = material->textures[srv::ALBEDO];
            if (ctx.isDeferred) {
                const auto params = MakeMarkedGBufferParams(*material);
                resources.Update(occlusion.opaqueOccluderMaterialCB, params.data(), params.size());
                draw.constantBuffers[cb::MATERIAL] = occlusion.opaqueOccluderMaterialCB;
            } else {
                if (!resources.Get(material->shader) || !resources.Get(material->paramsBuffer)) {
                    continue;
                }
                draw.constantBuffers[cb::MATERIAL] = material->paramsBuffer;
            }
            if (!IsViewOcclusionCurrent(ctx)) {
                return false;
            }
            SubmitCounted(ctx, draw);
            occluderItems[index] = true;
            submitted = true;
        }
    }
    return submitted;
}

void RequestOpaqueOccluderPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<RenderTargetTag> target)
{
    const auto scene = ctx.renderInputs;
    if (!target.IsValid() || !scene || scene->items.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    if (!resources.Get(occlusion.opaqueOccluderDepthShader)) {
        occlusion.opaqueOccluderDepthShader = resources.Shaders().Load("Assets/Shaders/Pipeline/OpaqueOccluderDepth.hlsl");
    }
    for (const auto& object : scene->Objects()) {
        if (!object.colorEligible || object.skinned || object.waterfallFarIndexStart || !MatchesView(ctx, object)
            || object.lodDither != 0.0f || object.leafWindBoundsPadding != 0.0f) {
            continue;
        }
        if (!object.itemCount || object.firstItem >= scene->items.size()
            || object.itemCount > scene->items.size() - object.firstItem) {
            continue;
        }
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene->items[index];
            const auto* material = MeshOcclusionMaterial(ctx, item);
            if (!material || UsesClusteredDepth(ctx, object, item) || !material->shaderCapabilities.SupportsGBuffer()) {
                continue;
            }
            RequestDrawPipeline(sink, occlusion.opaqueOccluderDepthShader, MaterialPipeline(ctx, item.material), target);
        }
    }
}

GpuHiZ ReadViewGpuHiZ(const RenderPassContext& ctx)
{
    if (!ctx.gpuOcclusionEnabled || !ctx.Res().Blackboard(bbkey::OCCLUDER_DEPTH_READY) || !IsViewOcclusionCurrent(ctx)) {
        return {};
    }
    return {ctx.Res().StructuredBuffer(OCCLUSION_HIZ), ctx.width, ctx.height, true};
}

void CullOccludedMeshes(RenderPassContext& ctx, const GpuHiZ& hierarchy)
{
    const auto scene = ctx.renderInputs;
    if (!scene || !hierarchy.depths.IsValid()) {
        return;
    }
    constexpr uint32_t GROUP_SIZE = 64;
    constexpr uint32_t MAX_CANDIDATES = 65535u * GROUP_SIZE;
    if (scene->items.size() > MAX_CANDIDATES) {
        return;
    }
    std::vector<MeshOcclusionCandidate> candidates;
    auto& occlusionArguments = ctx.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS);
    occlusionArguments.assign(scene->items.size(), UINT32_MAX);
    ctx.Res().Blackboard(bbkey::OCCLUSION_COUNTED).assign(scene->Objects().size(), false);
    for (const auto& object : scene->Objects()) {
        if (!object.colorEligible || object.skinned || object.waterfallFarIndexStart
            || !MatchesView(ctx, object) || object.leafWindBoundsPadding < 0.0f) {
            continue;
        }
        if (object.firstItem > scene->items.size() || object.itemCount > scene->items.size() - object.firstItem) {
            continue;
        }
        const auto bounds = RenderBounds(ctx, object);
        if (bounds.radius <= 0.0f
            || EvaluateVisibility(CullingView(ctx), {bounds.center, bounds.radius, DrawDistance(ctx, object)})
                != VisibilityResult::VISIBLE) {
            continue;
        }
        for (uint32_t index = object.firstItem; index < object.firstItem + object.itemCount; ++index) {
            const auto& item = scene->items[index];
            if (!MeshOcclusionMaterial(ctx, item) || UsesClusteredDepth(ctx, object, item)) {
                continue;
            }
            occlusionArguments[index] = static_cast<uint32_t>(candidates.size());
            candidates.push_back({{bounds.center, bounds.radius}, item.Geometry().indexCount});
        }
    }
    if (candidates.empty()) {
        return;
    }

    auto& resources = ctx.resources;
    auto& occlusion = resources.Lifetime().AcquireOwnedSystem<MeshOcclusionResources>();
    if (!resources.Get(occlusion.meshOcclusionShader)) {
        occlusion.meshOcclusionShader = resources.Shaders().Load("Assets/Shaders/Pipeline/MeshOcclusionCull.cs.hlsl");
    }
    if (!resources.Get(occlusion.meshOcclusionViewCB)) {
        occlusion.meshOcclusionViewCB = resources.Buffers().CreateConstant(sizeof(MeshOcclusionView));
    }
    if (!resources.Get(occlusion.meshOcclusionShader) || !resources.Get(occlusion.meshOcclusionViewCB)) {
        return;
    }
    const auto inputs = occlusion.meshOcclusionCandidates.Acquire(resources, candidates.size(), sizeof(MeshOcclusionCandidate));
    const auto arguments = occlusion.meshOcclusionArguments.Acquire(resources, candidates.size(), OCCLUSION_DRAW_ARGUMENT_STRIDE);
    if (!resources.Get(inputs) || !resources.Get(arguments) || !IsViewOcclusionCurrent(ctx)) {
        return;
    }
    const auto frame = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    const MeshOcclusionView view{frame.viewProjection, ctx.width, ctx.height, static_cast<uint32_t>(candidates.size())};
    resources.Update(occlusion.meshOcclusionViewCB, &view, sizeof(view));
    resources.Update(inputs, candidates.data(), candidates.size() * sizeof(MeshOcclusionCandidate));
    ComputeCall compute;
    compute.shader = occlusion.meshOcclusionShader;
    compute.constantBuffers[cb::MESH_OCCLUSION_VIEW] = occlusion.meshOcclusionViewCB;
    compute.srvBuffers[srv::CULL_CANDIDATES] = inputs;
    compute.srvBuffers[srv::TERRAIN_HIZ] = hierarchy.depths;
    compute.uavBuffers[StructuredUavIndex(uav::MESH_OCCLUSION_ARGUMENTS)] = arguments;
    compute.dispatchX = (view.candidateCount + GROUP_SIZE - 1) / GROUP_SIZE;
    if (IsViewOcclusionCurrent(ctx) && ctx.commands.TryDispatch(compute, resources) && IsViewOcclusionCurrent(ctx)) {
        ctx.resourceRegistry.BindStructuredBuffer(OCCLUSION_DRAW_ARGUMENTS, arguments);
    }
}

bool BindMeshOcclusionArguments(RenderPassContext& ctx, const RenderInputs& scene, size_t index,
    ResourceHandle<StructuredBufferTag> arguments, DrawCall& draw)
{
    if (!arguments.IsValid() || ctx.renderInputs.get() != &scene) {
        return false;
    }
    const auto& occlusionArguments = ctx.Res().Blackboard(bbkey::OCCLUSION_MESH_ARGUMENTS);
    if (index >= occlusionArguments.size() || occlusionArguments[index] == UINT32_MAX || !IsViewOcclusionCurrent(ctx)) {
        return false;
    }
    const auto& item = scene.items[index];
    draw.indirectArguments = arguments;
    draw.indirectArgumentOffset = uint64_t{occlusionArguments[index]} * OCCLUSION_DRAW_ARGUMENT_STRIDE;
    auto& counted = ctx.Res().Blackboard(bbkey::OCCLUSION_COUNTED);
    if (item.Geometry().objectIndex < counted.size() && !counted[item.Geometry().objectIndex]) {
        counted[item.Geometry().objectIndex] = true;
        ++ctx.statsGpuVisibilityUnknownObjects;
    }
    return true;
}

void PrepareViewOcclusion(RenderPassContext& ctx, OcclusionPasses passes)
{
    ctx.occlusionGpuRows = {};
    ctx.occlusionPreparedScene.reset();
    ctx.occlusionPreparedCuller = nullptr;
    auto* const culler = ctx.occlusionCuller;
    if (!culler || !ctx.occlusionCullingEnabled) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Prepare");
    culler->Reset(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    const uint64_t cullerVersion = culler->GetDepthResetCount();
    // Native reads may pump callbacks; a matching version on another culler does not prove this view.
    const auto sameCuller = [&] {
        return ctx.occlusionCuller == culler && culler->GetDepthResetCount() == cullerVersion;
    };
    ctx.occlusionPreparedCullerVersion = cullerVersion;
    const auto input = ctx.renderInputs;
    if (!input || ctx.settings.IsWireframe()) {
        return;
    }
    ctx.occlusionPreparedScene = input;
    ctx.occlusionPreparedSerial = input->snapshotSerial;
    ctx.occlusionPreparedSceneGeneration = input->sceneGeneration;
    ctx.occlusionPreparedFrame = input->frameStamp;
    ctx.occlusionPreparedView = CaptureOcclusionView(ctx);
    ctx.occlusionPreparedPassOverrides = ctx.settings.passOverrides;
    ctx.occlusionPreparedResourceEpoch = ctx.resources.Lifetime().CurrentEpoch();
    ctx.occlusionPreparedResourceFrame = ctx.resources.Lifetime().FrameStamp();
    auto& terrainRaster = ctx.resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    if (!sameCuller()) {
        return;
    }
    const bool terrainEnabled = ctx.isDeferred ? passes.terrainGBuffer : passes.terrainForward;
    const auto terrainShader = ctx.isDeferred ? terrainRaster.terrainGBufferShader : terrainRaster.terrainShader;
    const bool terrainReady = terrainEnabled && ctx.resources.Get(terrainShader);
    if (!sameCuller()) {
        return;
    }
    if (terrainReady) {
        RasterTerrainOccluders(ctx);
        if (!sameCuller()) {
            return;
        }
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Meshes");
    OccluderMeshScratch meshScratch;
    meshScratch.projectionScaleY = std::abs(ctx.camera.GetProjectionMatrix().m[1][1]);
    for (const auto& object : input->Objects()) {
        if (!object.colorEligible || !MatchesView(ctx, object)) {
            continue;
        }
        if (object.firstItem > input->items.size() || object.itemCount > input->items.size() - object.firstItem) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input->items[i];
            if (!HasColorGeometry(item) || item.Geometry().indexCount == 0 || item.Geometry().vertexCount == 0) {
                continue;
            }
            const auto route = ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred);
            const bool gbuffer = route == GeometryRoute::GBuffer;
            if (route == GeometryRoute::ForwardTransparent || (gbuffer ? !passes.meshGBuffer : !passes.meshForward)) {
                continue;
            }
            const auto& material = item.material;
            if (!IsOpaqueBlend(material.capabilities.blend) || material.depthBias != 0
                || material.depthBiasSlope != 0 || !HasOpaqueOccluderCoverage(ctx, object, material)) {
                continue;
            }
            const auto bounds = RenderBounds(ctx, object);
            if (EvaluateVisibility(CullingView(ctx), {bounds.center, bounds.radius, DrawDistance(ctx, object)})
                != VisibilityResult::VISIBLE) {
                continue;
            }
            const float interior = item.Geometry().occluderRadius;
            if (interior <= 0) {
                RasterMeshOccluder(ctx, object, item, bounds, gbuffer ? ctx.handles.gbufferShader : material.shader, meshScratch);
                if (!sameCuller()) {
                    return;
                }
                continue;
            }
            // Get は CPU 描画完了待機を伴うため、被覆を証明できない候補と画面外候補には呼ばない。
            const bool vertexReady = ctx.resources.Get(item.Geometry().vertexBuffer) != nullptr;
            if (!sameCuller()) {
                return;
            }
            if (!vertexReady) {
                continue;
            }
            const bool indexReady = ctx.resources.Get(item.Geometry().indexBuffer) != nullptr;
            if (!sameCuller()) {
                return;
            }
            if (!indexReady) {
                continue;
            }
            const auto shader = gbuffer ? ctx.handles.gbufferShader : material.shader;
            const bool shaderReady = ctx.resources.Get(shader) != nullptr;
            if (!sameCuller()) {
                return;
            }
            if (!shaderReady) {
                continue;
            }
            culler->TestAndRaster(bounds.center, bounds.radius, interior);
        }
    }
    if (ctx.occlusionPreparedScene == input && ctx.renderInputs == input
        && sameCuller()) {
        ctx.occlusionPreparedCuller = culler;
    }
}

namespace {

/// @brief 描画状態が一致する PSO を再利用し、無ければ登録する。
ResourceHandle<PipelineStateTag> GetOrCreateCachedMaterialPSO(
    ResourceManager& resources, const PipelineStateDesc& desc)
{
    // ビットパッキングは enum 値追加時にサイレントなキー衝突が起きるため、構造体を直接比較する std::map を使う。
    struct DescLess {
        bool operator()(const renderer::PipelineStateDesc& a,
                        const renderer::PipelineStateDesc& b) const noexcept {
            if (a.rasterizer != b.rasterizer) {
                return a.rasterizer < b.rasterizer;
            }
            if (a.blend      != b.blend) {
                return a.blend      < b.blend;
            }
            if (a.depth      != b.depth) {
                return a.depth      < b.depth;
            }
            if (a.depthBias  != b.depthBias) {
                return a.depthBias  < b.depthBias;
            }
            return a.depthBiasSlope < b.depthBiasSlope;
        }
    };
    static std::map<renderer::PipelineStateDesc,
                    renderer::ResourceHandle<renderer::PipelineStateTag>,
                    DescLess> s_cache;
    auto it = s_cache.find(desc);
    if (it != s_cache.end()) {
        // Reset や別 ResourceManager で同じ番号が再利用されても、失効・別設定の PSO を返さない。
        if (const auto* existing = resources.Get(it->second)) {
            const auto& cached = existing->GetDesc();
            if (!DescLess{}(cached, desc) && !DescLess{}(desc, cached)) {
                return it->second;
            }
        }
    }
    auto handle = resources.Pipelines().Create(desc);
    s_cache[desc] = handle;
    return handle;
}

} // namespace

renderer::ResourceHandle<renderer::PipelineStateTag> GetOrCreateMaterialPSO(
    renderer::ResourceManager& resources,
    renderer::BlendMode        blend,
    bool                       doubleSided,
    int32_t                    depthBias,
    float                      depthBiasSlope,
    bool                       wireframe)
{
    // 両面描画はバックフェースカリングを無効化する。
    const renderer::RasterizerMode raster = wireframe
        ? (doubleSided ? renderer::RasterizerMode::WIREFRAME_NOCULL : renderer::RasterizerMode::WIREFRAME)
        : (doubleSided ? renderer::RasterizerMode::SOLID_NOCULL : renderer::RasterizerMode::SOLID);
    // 半透明・加算は深度書き込みをオフにし、背後のオブジェクトが透けて見えるようにする。
    const renderer::DepthMode depth = (IsOpaqueBlend(blend))
        ? renderer::DepthMode::DEPTH_ON
        : renderer::DepthMode::DEPTH_READ;

    return GetOrCreateCachedMaterialPSO(resources, {raster, blend, depth, depthBias, depthBiasSlope});
}

ResourceHandle<PipelineStateTag> GetOrCreateOpaqueShadowPSO(
    ResourceManager& resources, bool doubleSided, int32_t depthBias, float depthBiasSlope)
{
    const auto raster = doubleSided ? RasterizerMode::SOLID_NOCULL : RasterizerMode::SOLID;
    return GetOrCreateCachedMaterialPSO(resources,
        {raster, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_WRITE_NO_PS, depthBias, depthBiasSlope});
}


ShadowConstantsCB MakeShadowConstants(const RenderPassContext& ctx)
{
    const auto& rs = ctx.settings;
    ShadowConstantsCB data{};

    // 全カスケードが共有する 1 枚のアトラスなので、テクセルサイズはアトラス全体基準。
    // カスケード内 UV → アトラス UV への写像は HLSL 側 (cascadeAtlasRect) が行う。
    const float texel = 1.0f / static_cast<float>((std::max)(rs.shadow.mapResolution, 1u));
    data.shadowMapTexelSize[0] = texel;
    data.shadowMapTexelSize[1] = texel;

    const int count = std::clamp(ctx.Lighting().shadowCascadeCount, 1, renderer::kMaxShadowCascades);
    data.cascadeCount     = count;
    data.cascadeBlend     = std::clamp(rs.shadow.cascadeBlend, 0.0f, 0.5f);
    // 可視化は分割している時だけ意味がある。1 分割で有効なままだと画面全体が
    // カスケード 0 の色に染まるだけなので、ここで落とす。
    data.cascadeDebugView = (rs.shadow.debugVisualizeCascades && count > 1) ? 1 : 0;

    float bias[renderer::kMaxShadowCascades] = {};
    for (int i = 0; i < renderer::kMaxShadowCascades; ++i) {
        // 未使用スロットは最遠カスケードで埋める。HLSL 側は cascadeCount までしか
        // 見ないが、未初期化の行列が残ると RenderDoc 等で追うときに紛らわしい。
        const ShadowCascade& cascade = ctx.Lighting().shadowCascades[(i < count) ? i : count - 1];
        data.cascadeViewProjection[i] = cascade.viewProjection;
        data.cascadeAtlasRect[i]      = cascade.atlasRect;
        bias[i]                       = cascade.biasNDC;
    }
    data.cascadeBias = { bias[0], bias[1], bias[2], bias[3] };
    data.cascadeSplitFar = {
        ctx.Lighting().shadowCascades[0].splitFar,
        ctx.Lighting().shadowCascades[(std::min)(1, count - 1)].splitFar,
        ctx.Lighting().shadowCascades[(std::min)(2, count - 1)].splitFar,
        ctx.Lighting().shadowCascades[(std::min)(3, count - 1)].splitFar
    };
    const math::Vector3 forward = ctx.camera.GetForward();
    data.shadowCameraPosition = { ctx.camera.m_position.x, ctx.camera.m_position.y, ctx.camera.m_position.z, 0.0f };
    data.shadowCameraForward = { forward.x, forward.y, forward.z, 0.0f };

    // 単一のライト行列で足りるパス向け (= 最遠カスケード)。
    // cascadeCount == 1 のときはカスケード 0 と同一なので、従来の単一シャドウマップ経路と一致する。
    data.lightViewProjection = ctx.Lighting().lightVP;
    data.shadowBias          = ctx.Lighting().shadowBiasNDC;
    data.shadowStrength      = ctx.Lighting().shadowStrength;
    data.shadowPcfRadius     = rs.shadow.pcfRadius;

    data.cloudShadowStrength = ctx.Lighting().cloudShadowStrength;
    data.cloudShadowCoverage = ctx.Lighting().cloudShadowCoverage;
    data.cloudShadowScale    = ctx.Lighting().cloudShadowScale;
    data.cloudShadowSpeed    = ctx.Lighting().cloudShadowSpeed;
    data.cloudShadowTime     = ctx.Lighting().cloudShadowTime;
    data.cloudShadowWindX    = ctx.Lighting().cloudShadowWindX;
    data.cloudShadowWindZ    = ctx.Lighting().cloudShadowWindZ;

    return data;
}

void UpdateShadowConstants(RenderPassContext& ctx)
{
    const auto data = MakeShadowConstants(ctx);
    ctx.resources.Update(ctx.handles.shadowCB, &data, sizeof(data));
}

PunctualShadowConstantsCB MakePunctualShadowConstants(const RenderPassContext& ctx)
{
    const auto& rs = ctx.settings;
    PunctualShadowConstantsCB data{};

    // 全スロットが 1 枚のアトラスを共有するので、テクセルサイズはアトラス全体基準。
    // タイル内 UV → アトラス UV への写像は HLSL 側 (punctualShadowRect) が行う。
    const float texel =
        1.0f / static_cast<float>((std::max)(ctx.Lighting().punctualShadowResolution, 1u));
    data.punctualShadowTexel[0] = texel;
    data.punctualShadowTexel[1] = texel;
    data.punctualShadowPcf      = std::clamp(rs.shadow.punctualPcfRadius, 0, 3);

    // 未使用スロットは 0 のまま残す。HLSL 側は punctualShadowCount までしか見ない。
    const int count = std::clamp(ctx.Lighting().punctualShadowViewCount, 0, kMaxPunctualShadows);
    data.punctualShadowCount = count;
    for (int i = 0; i < count; ++i) {
        const PunctualShadowView& view = ctx.Lighting().punctualShadowViews[i];
        data.punctualShadowVP[i]     = view.viewProjection;
        data.punctualShadowRect[i]   = view.atlasRect;
        data.punctualShadowParams[i] =
            { view.biasNDC, view.shadowStrength, view.penumbraTexels, 0.0f };
    }

    data.lightCookieTexel[0] = 1.0f / static_cast<float>(kLightCookieAtlasWidth);
    data.lightCookieTexel[1] = 1.0f / static_cast<float>(kLightCookieAtlasHeight);
    const int cookieCount = std::clamp(ctx.Lighting().lightCookieViewCount, 0, kMaxLightCookies);
    data.lightCookieCount = cookieCount;
    for (int i = 0; i < cookieCount; ++i) {
        data.lightCookieVP[i]   = ctx.Lighting().lightCookieViews[i].viewProjection;
        data.lightCookieRect[i] = ctx.Lighting().lightCookieViews[i].atlasRect;
    }

    // レガシー経路の「大きさを持つ光源」。b3 に型が無いので実体ごと載せる。
    // レイアウトは PunctualShadowConstants.hlsli のコメントと FBZZ_PunctualAt が正本。
    const int shapedCount = std::clamp(ctx.Lighting().legacyShapedLightCount, 0, kMaxLegacyShapedLights);
    data.legacyShapedLightCount = shapedCount;
    for (int i = 0; i < shapedCount; ++i) {
        const PunctualLightGPU& a = ctx.Lighting().legacyShapedLights[i];
        math::Vector4* dst = &data.legacyShapedLight[i * kLegacyShapedLightStride];
        dst[0] = { a.position,  a.range };
        dst[1] = { a.color,     a.intensity };
        dst[2] = { a.direction, 0.0f };
        dst[3] = { a.tangent,   a.halfWidth };
        dst[4] = { a.bitangent, a.halfHeight };
        // y は両面フラグ。PunctualLightGPU では outerCos の枠に載せてある。
        // z は影のスロット番号。legacyPunctualSlots は b3 の 12 枠に紐付いた表なので、
        // b3 に席の無い「大きさを持つ光源」はそこから引けない。空いている枠へ載せる。
        dst[5] = { static_cast<float>(a.type), a.outerCos,
                   static_cast<float>(a.shadowIndex), 0.0f };
    }

    // レガシー経路のスロット番号と光源半径。「無し」は -1 (ctx 側の既定値がそう)。0 は「スロット 0」という有効な番号のため 0 埋めでは済ませられず、影を持たないライトが他のライトのシャドウマップを引いてしまう。
    for (int i = 0; i < kMaxLegacyPunctualLights; ++i) {
        data.legacyPunctualSlots[i] = {
            static_cast<float>(ctx.Lighting().legacyShadowSlots[i]),
            static_cast<float>(ctx.Lighting().legacyCookieSlots[i]),
            ctx.Lighting().legacySourceRadius[i],
            0.0f
        };
    }

    return data;
}

void UpdatePunctualShadowConstants(RenderPassContext& ctx)
{
    if (!ctx.handles.punctualShadowCB.IsValid()) {
        return;
    }
    const auto data = MakePunctualShadowConstants(ctx);
    ctx.resources.Update(ctx.handles.punctualShadowCB, &data, sizeof(data));
}


math::Vector3 ComputeCameraFacingRibbonNormal(
    const math::Vector3& direction, const math::Vector3& cameraPos, const math::Vector3& point)
{
    // 帯の面をカメラへ向けるには、幅方向を「進行方向 × 視線方向」に取る。
    math::Vector3 up = cameraPos - point;
    if (up.LengthSq() > math::EPSILON * math::EPSILON) {
        up = up.Normalized();
    }
    else {
        up = math::Vector3::UP;
    }
    // 進行方向と視線がほぼ平行だと外積が退化して帯が消える。安定な軸へ逃がす。
    if (std::abs(math::Vector3::Dot(direction, up)) > 0.99f) {
        up = math::Vector3::UP;
    }
    if (std::abs(math::Vector3::Dot(direction, up)) > 0.99f) {
        up = math::Vector3::RIGHT;
    }

    const math::Vector3 normal = math::Vector3::Cross(direction, up);
    return normal.LengthSq() > math::EPSILON * math::EPSILON
        ? normal.Normalized() : math::Vector3::RIGHT;
}



}
