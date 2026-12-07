/// @file    WaterPatchVisitor.cpp
/// @brief   水面パッチの選択 (クラスター・四分木パッチ・固定チャンク) と、波の変位込みの視錐台・遮蔽判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterPatchDraw.hpp"
#include "WaterHorizonDomain.hpp"
#include <Graphics/Passes/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Passes/Geometry/ViewOcclusion.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Effects/Surfaces/WaterGrid.hpp>
#include <Graphics/Renderer/Geometry/SurfacePatchMorph.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
namespace fbzz::renderer {

bool WaterPatchVisitor::IsAabbVisible(const math::Frustum& frustum, const math::Matrix4& world,
    const math::Vector3& localMin, const math::Vector3& localMax, const WaterWaveMargin& margin)
{
    const math::Vector3 localCenter = {
        (localMin.x + localMax.x) * 0.5f,
        (localMin.y + localMax.y) * 0.5f,
        (localMin.z + localMax.z) * 0.5f,
    };
    const math::Vector3 localExtents = {
        (localMax.x - localMin.x) * 0.5f,
        (localMax.y - localMin.y) * 0.5f,
        (localMax.z - localMin.z) * 0.5f,
    };

    const math::Vector4 center =
        world * math::Vector4{ localCenter.x, localCenter.y, localCenter.z, 1.0f };
    // 回転した箱を軸並行で包み直す = |M| を half-extent に掛ける。
    auto projectRow = [&](int row) {
        return std::abs(world.m[row][0]) * localExtents.x
             + std::abs(world.m[row][1]) * localExtents.y
             + std::abs(world.m[row][2]) * localExtents.z;
    };
    // 波は world m の変位なので、Transform 後の箱に安全域を加える。
    const math::Vector3 extents = { projectRow(0) + margin.horizontal,
        projectRow(1) + margin.vertical, projectRow(2) + margin.horizontal };
    return frustum.IntersectsAABB({ center.x, center.y, center.z }, extents);
}

/// @brief 頂点シェーダーと同じ有限格子の写像をチャンクの境界へ適用する。
/// @note 格子の集中はビューごとに異なる。抽出時の等間隔 AABB では近景チャンクを誤って捨てる。
/// @see https://developer.nvidia.com/gpugems/gpugems2/part-ii-shading-lighting-and-shadows/chapter-18-using-vertex-texture-displacement GPU Gems 2 Chapter 18, camera-centered grid
void WaterPatchVisitor::FocusChunkBounds(const RenderWaterInput& input, const math::Vector2& focus,
    math::Vector3& outMin, math::Vector3& outMax)
{
    if (input.constants.gridParams.x <= 0.5f) {
        return;
    }
    const auto& world = input.constants.worldMatrix;
    const math::Vector3 axisX = { world.m[0][0], world.m[1][0], world.m[2][0] };
    const math::Vector3 axisZ = { world.m[0][2], world.m[1][2], world.m[2][2] };
    auto mapAxis = [&](float minimum, float maximum, float extent, const math::Vector3& axis,
                       uint32_t resolution, float axisFocus) {
        const float axisScale = (std::max)(axis.Length(), 1.0e-4f);
        const float nearCellSize = input.constants.gridParams.y / axisScale;
        // CPU/GPU の積和の丸めで中心の量子化が 1 セル違っても、見えるチャンクを捨てない。
        return math::Vector2{
            WaterGridAxisPosition(minimum / extent + 0.5f, extent, resolution, axisFocus, nearCellSize) - nearCellSize,
            WaterGridAxisPosition(maximum / extent + 0.5f, extent, resolution, axisFocus, nearCellSize) + nearCellSize
        };
    };
    const auto x = mapAxis(outMin.x, outMax.x, input.aabbMax.x - input.aabbMin.x, axisX,
                           static_cast<uint32_t>(input.constants.gridParams.z), focus.x);
    const auto z = mapAxis(outMin.z, outMax.z, input.aabbMax.z - input.aabbMin.z, axisZ,
                           static_cast<uint32_t>(input.constants.gridParams.w), focus.y);
    outMin.x = x.x;
    outMax.x = x.y;
    outMin.z = z.x;
    outMax.z = z.y;
}

void WaterPatchVisitor::SetPatchConstants(WaterCB& cb, const SurfacePatch& patch, uint32_t cellsPerPatch)
{
    cb.patchRect = {patch.uvMin.x, patch.uvMin.y, patch.uvMax.x, patch.uvMax.y};
    cb.patchCellSize = {patch.cellSize.x, patch.cellSize.y, 1.0f, static_cast<float>(cellsPerPatch)};
    for (size_t edge = 0; edge < 4; ++edge) {
        cb.patchEdgeCellSize[edge] = {patch.edgeCellSize[edge].x, patch.edgeCellSize[edge].y, 0.0f, 0.0f};
        cb.patchCornerCellSize[edge] = {patch.cornerCellSize[edge].x, patch.cornerCellSize[edge].y, 0.0f, 0.0f};
    }
}

void WaterPatchVisitor::SetPatchMorphConstants(WaterCB& cb, const SurfacePatch& patch,
    const SurfacePatchLodSettings& settings, bool enabled, uint8_t axisMask)
{
    cb.patchMorphParams = {enabled ? 1.0f : 0.0f, settings.morphTransitionWidth,
        static_cast<float>(patch.depth), static_cast<float>(axisMask)};
    cb.patchMorphCellSize = {patch.morphCellSize.x, patch.morphCellSize.y, 0.0f, 0.0f};
}

WaterRasterIndices WaterPatchVisitor::SelectRasterIndices(ResourceHandle<BufferTag> list, uint32_t listCount,
    const WaterStripIndices& strip, bool useStrip)
{
    if (useStrip && strip.buffer.IsValid() && strip.count >= 3u) {
        return {strip.buffer, strip.count, listCount / 3u};
    }
    return {list, listCount};
}

/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/water-meshing-system-and-surface-rendering-in-unreal-engine View-dependent water mesh density.
/// @note The error includes both samples of the shader displacement. A near-plane crossing always retains the fine cut.
bool WaterPatchVisitor::ClusterErrorFits(const WaterSurfaceCluster& cluster, const math::Matrix4& localToClip,
    const math::Matrix4& worldToClip, const WaterWaveMargin& margin, uint32_t width, uint32_t height,
    float maximumErrorPixels)
{
    const auto center = (cluster.boundsMin + cluster.boundsMax) * 0.5f;
    const auto extent = (cluster.boundsMax - cluster.boundsMin) * 0.5f;
    std::array<float, 4> clipCenter{}, clipExtent{}, clipError{};
    for (size_t row = 0; row < 4; ++row) {
        const float* local = localToClip.m[row];
        const float* world = worldToClip.m[row];
        const float wave = (std::abs(world[0]) + std::abs(world[2])) * margin.horizontal
            + std::abs(world[1]) * margin.vertical;
        clipCenter[row] = local[0] * center.x + local[1] * center.y + local[2] * center.z + local[3];
        clipExtent[row] = std::abs(local[0]) * extent.x + std::abs(local[1]) * extent.y
            + std::abs(local[2]) * extent.z;
        clipError[row] = math::Vector3{local[0], local[1], local[2]}.Length() * cluster.error + 2.0f * wave;
    }
    const float minW = clipCenter[3] - clipExtent[3];
    if (!(minW > clipError[3] + 1.0e-6f)
        || !(minW - clipCenter[2] > clipExtent[2] + clipError[2] + clipError[3])) {
        return false;
    }
    const auto pixelError = [&](size_t row, uint32_t size) {
        const float maxNdc = (std::abs(clipCenter[row]) + clipExtent[row]) / minW;
        return (clipError[row] + maxNdc * clipError[3]) * (0.5f * static_cast<float>(size))
            / (minW - clipError[3]);
    };
    const float error = std::hypot(pixelError(0, width), pixelError(1, height));
    return std::isfinite(error) && error <= maximumErrorPixels;
}

WaterPatchVisitor::WaterPatchVisitor(const RenderWaterInput& input, RenderPassContext& ctx,
    const WaterPatchVisitOptions& options)
    : m_input(input)
    , m_ctx(ctx)
    , m_options(options)
    , m_lodCamera(options.lodCameraOverride ? *options.lodCameraOverride
        : (options.cameraOverride ? *options.cameraOverride : ctx.camera))
    , m_cb(input.constants)
{
    const Camera* cameraOverride = options.cameraOverride;
    const Camera& camera = cameraOverride ? *cameraOverride : ctx.camera;
    m_frustumEnabled = cameraOverride != nullptr || ctx.frustumCullingEnabled;
    m_lodViewportHeight = options.viewportHeight == 0 ? ctx.height : options.viewportHeight;
    m_frustum = !cameraOverride ? ctx.cameraFrustum : nullptr;
    if (!m_frustum) {
        m_computedFrustum.emplace(math::Frustum::FromViewProjection(camera.GetGpuViewProjection()));
        m_frustum = &*m_computedFrustum;
    }
    m_cb.wvpMatrix = MakeJitteredProjection(camera, cameraOverride ? 0.0f : ctx.taaJitterNdcX,
        cameraOverride ? 0.0f : ctx.taaJitterNdcY) * camera.GetViewMatrix() * m_cb.worldMatrix;
}

bool WaterPatchVisitor::IsOccluded(const math::Vector3& low, const math::Vector3& high, float margin,
    bool includedInStatistics)
{
    if (m_options.cameraOverride || !IsViewAabbOccluded(m_ctx, m_cb.worldMatrix, low, high, margin)) {
        return false;
    }
    if (m_options.countStatistics && includedInStatistics) {
        ++m_ctx.statsOcclusionCulled;
    }
    return true;
}

void WaterPatchVisitor::Visit(const WaterPatchSink& submit)
{
    if (VisitClusters(submit)) {
        return;
    }
    if (m_input.adaptivePatchLod) {
        VisitAdaptivePatches(submit);
        return;
    }
    VisitChunks(submit);
}

bool WaterPatchVisitor::VisitClusters(const WaterPatchSink& submit)
{
    const RenderWaterInput& input = m_input;
    RenderPassContext& ctx = m_ctx;
    WaterCB& cb = m_cb;
    const bool countStatistics = m_options.countStatistics;
    const bool frustumEnabled = m_frustumEnabled;
    const math::Frustum* frustum = m_frustum;
    const Camera& lodCamera = m_lodCamera;
    const uint32_t lodViewportHeight = m_lodViewportHeight;
    const bool hasClusters = input.surfaceClusters
        && !input.surfaceClusters->empty() && input.surfaceClusterIndices.IsValid()
        && input.patches.size() == 1u && ctx.width > 0 && lodViewportHeight > 0;
    if (!hasClusters) {
        return false;
    }
    FBZZ_PROFILE_SCOPE("WaterRender::ClusterSelection");
    const auto& patch = input.patches.front();
    const auto& clusters = *input.surfaceClusters;
    const auto vertexBuffer = input.surfaceClusterVertices.IsValid()
        ? input.surfaceClusterVertices : patch.vertexBuffer;
    const auto worldToClip = lodCamera.GetGpuViewProjection();
    const auto localToClip = worldToClip * cb.worldMatrix;
    const float waveRadius = std::hypot(input.margin.horizontal * std::sqrt(2.0f), input.margin.vertical);
    cb.patchCellSize = {};
    std::vector<const WaterSurfaceCluster*> selected;
    selected.reserve(clusters.size() / 2 + 1);
    uint32_t selectedFineIndices = 0;
    for (size_t end = clusters.size(); end > 0;) {
        const auto& cluster = clusters[end - 1];
        if (countStatistics) {
            ++ctx.statsTotalObjects;
        }
        if (frustumEnabled && !IsAabbVisible(*frustum, cb.worldMatrix,
                cluster.boundsMin, cluster.boundsMax, input.margin)) {
            if (countStatistics) {
                ++ctx.statsFrustumCulled;
            }
        } else if (!IsOccluded(cluster.boundsMin, cluster.boundsMax, waveRadius)) {
            const bool leaf = cluster.firstDescendant == end - 1;
            if (leaf || ClusterErrorFits(
                    cluster, localToClip, worldToClip, input.margin, ctx.width, lodViewportHeight,
                    input.surfaceClusterErrorPixels)) {
                selected.push_back(&cluster);
                if (leaf) {
                    selectedFineIndices += cluster.indexCount;
                }
                end = cluster.firstDescendant;
                continue;
            }
            --end;
            continue;
        }
        // A rejected parent also encloses every finer candidate.
        end = cluster.firstDescendant;
    }
    if (selectedFineIndices == patch.indexCount) {
        // The complete fine cut uses the original triangle order for overlapping displaced water.
        submit(patch.vertexBuffer, WaterRasterIndices{patch.indexBuffer, patch.indexCount},
            cb, patch.aabbMin, patch.aabbMax);
        return true;
    }
    std::sort(selected.begin(), selected.end(), [](const auto* a, const auto* b) {
        return a->startIndex < b->startIndex;
    });
    WaterRasterIndices range{input.surfaceClusterIndices};
    for (const auto* cluster : selected) {
        if (range.count && range.startIndex + range.count != cluster->startIndex) {
            submit(vertexBuffer, range, cb, patch.aabbMin, patch.aabbMax);
            range.count = 0;
        }
        if (!range.count) {
            range.startIndex = cluster->startIndex;
        }
        range.count += cluster->indexCount;
    }
    if (range.count) {
        submit(vertexBuffer, range, cb, patch.aabbMin, patch.aabbMax);
    }
    return true;
}

void WaterPatchVisitor::VisitAdaptivePatches(const WaterPatchSink& submit)
{
    const RenderWaterInput& input = m_input;
    RenderPassContext& ctx = m_ctx;
    WaterCB& cb = m_cb;
    const bool countStatistics = m_options.countStatistics;
    const bool allowFarOcean = m_options.allowFarOcean;
    const bool gpuCulling = m_options.gpuCulling;
    const bool useStrip = m_options.useStrip;
    const Camera* lodCameraOverride = m_options.lodCameraOverride;
    const bool frustumEnabled = m_frustumEnabled;
    const math::Frustum* frustum = m_frustum;
    const Camera& lodCamera = m_lodCamera;
    const uint32_t lodViewportHeight = m_lodViewportHeight;
    const auto projection = lodCamera.GetProjectionMatrix();
    if (!input.patchVertexBuffer.IsValid()) {
        return;
    }
    SurfacePatchSurface surface;
    surface.localMin = {input.aabbMin.x, input.aabbMin.z};
    surface.localMax = {input.aabbMax.x, input.aabbMax.z};
    surface.worldMatrix = cb.worldMatrix;
    const math::Vector3 axisY{cb.worldMatrix.m[0][1], cb.worldMatrix.m[1][1], cb.worldMatrix.m[2][1]};
    const float inverseHeightScale = 1.0f / (std::max)(axisY.Length(), 1.0e-6f);
    surface.minHeight = -input.margin.vertical * inverseHeightScale;
    surface.maxHeight = input.margin.vertical * inverseHeightScale;
    const math::Vector3 axisX{cb.worldMatrix.m[0][0], cb.worldMatrix.m[1][0], cb.worldMatrix.m[2][0]};
    const math::Vector3 axisZ{cb.worldMatrix.m[0][2], cb.worldMatrix.m[1][2], cb.worldMatrix.m[2][2]};
    const math::Vector2 axisScale{axisX.Length(), axisZ.Length()};
    surface.horizontalDisplacement = input.margin.horizontal
        / (std::max)((std::min)(axisScale.x, axisScale.y), 1.0e-6f);
    math::Vector2 outerMin, outerMax;
    const bool horizon = allowFarOcean && ResolveWaterHorizonRectangle(input, lodCamera, outerMin, outerMax);
    if (horizon && !ResolveHorizonPatchDomain(outerMin, outerMax, axisScale, surface, cb.horizonPatchDomain)) {
        return;
    }
    SurfacePatchView view;
    view.cameraPosition = lodCamera.m_position;
    view.cameraForward = lodCamera.GetForward().Normalized();
    view.projectionScalePixels = std::abs(projection.m[1][1]) * static_cast<float>((std::max)(lodViewportHeight, 1u)) * 0.5f;
    view.viewportHeight = lodViewportHeight;
    view.minProjectionDistance = (std::max)(lodCamera.m_near, 0.001f);
    view.orthographic = lodCamera.m_projection == ProjectionMode::Orthographic;
    view.frustum = frustumEnabled ? frustum : nullptr;
    SurfacePatchView selectionView = view;
    selectionView.includeCulledPatches = true;
    std::optional<math::Frustum> lodFrustum;
    if (horizon && lodCameraOverride) {
        selectionView.frustum = nullptr;
        if (ctx.frustumCullingEnabled) {
            lodFrustum.emplace(math::Frustum::FromViewProjection(lodCamera.GetGpuViewProjection()));
            selectionView.frustum = &*lodFrustum;
        }
    }
    SurfacePatchLodSettings patchLod = input.patchLod;
    patchLod.morphEnabled = input.patchMorphEnabled;
    auto selection = ctx.surfacePatchSelectionCache.FindOwned(surface, patchLod, selectionView);
    SurfacePatchSelection computedSelection;
    if (!selection) {
        if (!SelectSurfacePatches(surface, patchLod, selectionView, computedSelection)) {
            return;
        }
        selection = ctx.surfacePatchSelectionCache.Store(surface, patchLod, selectionView, std::move(computedSelection));
    }
    cb.gridParams.x = 0.0f;
    cb.farOceanParams = {horizon ? 1.0f : 0.0f, horizon ? 1.0f : 0.0f,
        input.farOceanRippleFadeDistance, 0.0f};
    cb.patchMorphView = {view.cameraPosition.x, view.cameraPosition.y, view.cameraPosition.z,
        view.projectionScalePixels};
    cb.patchMorphForward = {view.cameraForward.x, view.cameraForward.y, view.cameraForward.z,
        view.orthographic ? 1.0f : 0.0f};
    cb.patchMorphMetric = {view.minProjectionDistance, patchLod.targetCellPixels,
        patchLod.nearDistance, patchLod.nearCellSize};
    for (const auto& patch : selection->patches) {
        // 選択と描画は変位・モーフ込みの同じ保守的な境界を使う。
        const bool frustumRejected = !IsSurfacePatchVisible(surface, patch, view);
        const bool selected = view.includeCulledPatches || !frustumRejected;
        if (!gpuCulling && !selected) {
            continue;
        }
        if (countStatistics && selected) {
            ++ctx.statsTotalObjects;
        }
        if (frustumRejected) {
            if (countStatistics && selected) {
                ++ctx.statsFrustumCulled;
            }
            if (!gpuCulling) {
                continue;
            }
        }
        const auto mask = patch.coarseEdgeMask;
        if (IsOccluded(patch.aabbMin, patch.aabbMax, 0.0f, selected && !frustumRejected)) {
            continue;
        }
        if (mask >= input.patchIndexBuffers.size() || !input.patchIndexBuffers[mask].IsValid()) {
            continue;
        }
        SetPatchConstants(cb, patch, patchLod.cellsPerPatch);
        SetPatchMorphConstants(cb, patch, patchLod, input.patchMorphEnabled, SURFACE_MORPH_AXIS_BOTH);
        const auto indices = SelectRasterIndices(input.patchIndexBuffers[mask],
            input.patchIndexCounts[mask], input.patchStrips[mask], useStrip);
        submit(input.patchVertexBuffer, indices, cb, patch.aabbMin, patch.aabbMax);
    }
}

void WaterPatchVisitor::VisitChunks(const WaterPatchSink& submit)
{
    const RenderWaterInput& input = m_input;
    RenderPassContext& ctx = m_ctx;
    WaterCB& cb = m_cb;
    const bool countStatistics = m_options.countStatistics;
    const bool useStrip = m_options.useStrip;
    const bool frustumEnabled = m_frustumEnabled;
    const math::Frustum* frustum = m_frustum;
    const Camera& lodCamera = m_lodCamera;
    math::Vector2 focus{};
    if (cb.gridParams.x > 0.5f) {
        focus = ResolveWaterGridFocus(cb.worldMatrix, lodCamera.m_position, lodCamera.GetForward(),
            {cb.gridParams.z, cb.gridParams.w}, cb.gridParams.y);
        cb.waveShapeParams.z = focus.x;
        cb.waveShapeParams.w = focus.y;
    }
    cb.patchCellSize = {};
    for (const auto& patch : input.patches) {
        if (countStatistics) {
            ++ctx.statsTotalObjects;
        }
        auto low = patch.aabbMin, high = patch.aabbMax;
        FocusChunkBounds(input, focus, low, high);
        if (frustumEnabled && !IsAabbVisible(*frustum, cb.worldMatrix, low, high, input.margin)) {
            if (countStatistics) {
                ++ctx.statsFrustumCulled;
            }
            continue;
        }
        if (IsOccluded(low, high, std::sqrt(2.0f * input.margin.horizontal * input.margin.horizontal
            + input.margin.vertical * input.margin.vertical))) {
            continue;
        }
        const auto indices = SelectRasterIndices(patch.indexBuffer, patch.indexCount, patch.strip, useStrip);
        submit(patch.vertexBuffer, indices, cb, low, high);
    }
}
}
