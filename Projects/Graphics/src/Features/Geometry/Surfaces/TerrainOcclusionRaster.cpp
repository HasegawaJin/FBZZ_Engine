/// @file    TerrainOcclusionRaster.cpp
/// @brief   地形を CPU の遮蔽カリング用深度バッファへ描く。高さ場として証明できなければ実形状の三角形で描く。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainChunkCulling.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainHeightFieldRaster.hpp"
#include "TerrainLodSelection.hpp"
#include "TerrainOcclusionProofMath.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer {

namespace {
/// @note 穴のないパッチの全表面が正面を向く場合だけ、投影境界の kernel 内にある矩形を使う。
/// @note 矩形の深度は全表面より遠い。内部 tessellation の継ぎ目に生じる未被覆セルを遮蔽漏れにしない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Underestimated coverage.
bool RasterTerrainKernel(RenderPassContext& ctx, const RenderTerrainPatch& patch, const math::Matrix4& world,
    std::span<const uint16_t> indices, const math::Matrix4& view, const math::Matrix4& projection,
    const math::Matrix4& inverseView)
{
    const auto& grid = patch.gpuPatch;
    if (grid.columns < 2 || grid.rows < 2 || patch.indexCountLOD[0] != (grid.columns - 1) * (grid.rows - 1) * 6u) {
        return false;
    }
    const auto& heights = patch.occlusion->heights;
    if (heights.size() != size_t(grid.columns) * grid.rows) {
        return false;
    }
    if (!HasFullTerrainTopology(*patch.occlusion, grid, indices)) {
        return false;
    }
    struct Point {
        double x, y;
    };
    // CPU 作業領域は容量だけを再利用し、ビューや LOD の投影結果は毎回捨てる。
    thread_local std::vector<Point> points;
    thread_local std::vector<uint8_t> projected;
    points.resize(heights.size());
    projected.assign(heights.size(), 0);
    float farthest = 0;
    const auto worldView = view * world;
    const auto project = [&](size_t i) {
        if (i >= heights.size()) {
            return false;
        }
        if (projected[i]) {
            return true;
        }
        const auto position = worldView * math::Vector4{float(grid.originX + i % grid.columns) * grid.cellSize,
            heights[i], float(grid.originZ + i / grid.columns) * grid.cellSize, 1};
        const auto clip = projection * position;
        if (!std::isfinite(position.z) || position.z <= ctx.camera.m_near || !std::isfinite(clip.w) || clip.w <= 0) {
            return false;
        }
        points[i] = {(double(clip.x) / clip.w + 1) * 0.5 * OcclusionCuller::kWidth,
            (1 - double(clip.y) / clip.w) * 0.5 * OcclusionCuller::kHeight};
        if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y)) {
            return false;
        }
        farthest = std::max(farthest, position.z);
        projected[i] = 1;
        return true;
    };
    const auto edge = [](const Point& a, const Point& b, const Point& p) {
        return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
    };
    if (indices.empty() || indices.size() % 3) {
        return false;
    }
    for (size_t i = 0; i < indices.size(); i += 3) {
        if (!project(indices[i]) || !project(indices[i + 1]) || !project(indices[i + 2])
            || edge(points[indices[i]], points[indices[i + 1]], points[indices[i + 2]]) <= 1.0e-8) {
            return false;
        }
    }
    thread_local std::vector<uint32_t> boundary;
    boundary.clear();
    for (uint32_t z = 0; z < grid.rows; ++z) {
        boundary.push_back(z * grid.columns);
    }
    for (uint32_t x = 1; x < grid.columns; ++x) {
        boundary.push_back((grid.rows - 1) * grid.columns + x);
    }
    for (uint32_t z = grid.rows - 1; z > 0; --z) {
        boundary.push_back((z - 1) * grid.columns + grid.columns - 1);
    }
    for (uint32_t x = grid.columns - 1; x > 1; --x) {
        boundary.push_back(x - 1);
    }
    thread_local std::vector<Point> polygon, clipped;
    polygon = {{0,0},{double(OcclusionCuller::kWidth),0},
        {double(OcclusionCuller::kWidth),double(OcclusionCuller::kHeight)},{0,double(OcclusionCuller::kHeight)}};
    for (size_t i = 0; i < boundary.size(); ++i) {
        if (!projected[boundary[i]] || !projected[boundary[(i + 1) % boundary.size()]]) {
            return false;
        }
        const auto a = points[boundary[i]], b = points[boundary[(i + 1) % boundary.size()]];
        const double inset = 0.01 * (std::abs(b.x - a.x) + std::abs(b.y - a.y));
        clipped.clear();
        for (size_t j = 0; j < polygon.size(); ++j) {
            const auto p = polygon[j], q = polygon[(j + 1) % polygon.size()];
            const double dp = edge(a, b, p) - inset, dq = edge(a, b, q) - inset;
            if (dp >= 0) {
                clipped.push_back(p);
            }
            if ((dp >= 0) != (dq >= 0)) {
                const double t = dp / (dp - dq);
                clipped.push_back({p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t});
            }
        }
        polygon.swap(clipped);
        if (polygon.size() < 3 || polygon.size() > 128) {
            return false;
        }
    }
    Point center{};
    double minX = polygon[0].x, maxX = minX, minY = polygon[0].y, maxY = minY;
    for (const auto& p : polygon) {
        center.x += p.x;
        center.y += p.y;
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }
    center.x /= polygon.size();
    center.y /= polygon.size();
    double halfX = (maxX - minX) * 0.5, halfY = (maxY - minY) * 0.5, scale = 1;
    for (size_t i = 0; i < polygon.size(); ++i) {
        const auto a = polygon[i], b = polygon[(i + 1) % polygon.size()];
        const double reach = std::abs(b.x - a.x) * halfY + std::abs(b.y - a.y) * halfX;
        if (reach > 0) {
            scale = std::min(scale, std::max(0.0, edge(a, b, center) / reach));
        }
    }
    halfX *= scale * 0.98;
    halfY *= scale * 0.98;
    if (halfX < 1 || halfY < 1) {
        return false;
    }
    const double planeZ = farthest + 0.05 + farthest * 0.00001;
    const double planeW = projection.m[3][2] * planeZ + projection.m[3][3];
    const auto unproject = [&](double x, double y) {
        // far の NDC 深度を逆投影すると精度を失うため、既知の view-Z の平面を直接解く。
        const double px = ((x * 2 / OcclusionCuller::kWidth - 1) * planeW
            - projection.m[0][2] * planeZ - projection.m[0][3]) / projection.m[0][0];
        const double py = ((1 - y * 2 / OcclusionCuller::kHeight) * planeW
            - projection.m[1][2] * planeZ - projection.m[1][3]) / projection.m[1][1];
        const auto p = inverseView * math::Vector4{float(px), float(py), float(planeZ), 1};
        return math::Vector3{p.x, p.y, p.z};
    };
    ctx.occlusionCuller->RasterQuad(unproject(center.x - halfX, center.y + halfY), unproject(center.x - halfX, center.y - halfY),
        unproject(center.x + halfX, center.y - halfY), unproject(center.x + halfX, center.y + halfY));
    return true;
}
} // namespace

void RasterTerrainOccluders(RenderPassContext& ctx)
{
    if (!ctx.renderInputs || !ctx.occlusionCuller || !ctx.occlusionCullingEnabled || ctx.settings.IsWireframe()) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Terrain");
    if (RasterTerrainHeightField(ctx)) {
        return;
    }
    struct Candidate {
        const RenderTerrainInput* input; ///< 候補のパッチを持つ地形。
        const RenderTerrainPatch* patch; ///< 候補のパッチ。
        int lod; ///< 描く LOD。
    };
    std::array<std::vector<Candidate>, TERRAIN_LOD_STEPS.size()> candidates;
    for (const auto& input : ctx.renderInputs->View().terrains) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        bool affine = world.m[3][0] == 0 && world.m[3][1] == 0 && world.m[3][2] == 0 && world.m[3][3] == 1;
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                affine = affine && std::isfinite(world.m[row][col]);
            }
        }
        if (!affine) {
            continue;
        }
        for (const auto& patch : input.patches) {
            if (!patch.occlusion || !HasTerrainBuffer(ctx.resources, patch.vertexBuffer)
                || (ctx.frustumCullingEnabled && ctx.cameraFrustum && !IsTerrainChunkVisible(*ctx.cameraFrustum,
                    world, patch.aabbMin, patch.aabbMax))) {
                continue;
            }
            const int lod = terrain_lod_detail::SelectTerrainLOD(input, patch, ctx.camera.m_position);
            const auto& indices = patch.occlusion->indices[lod];
            const auto& grid = patch.gpuPatch;
            // 実際に描画する LOD の GPU バッファと CPU 側の三角形が揃う場合だけ遮蔽に使う。
            const bool drawableLod = HasTerrainBuffer(ctx.resources, patch.indexBufferLOD[lod])
                && !indices.empty() && indices.size() % 3 == 0 && indices.size() == patch.indexCountLOD[lod];
            if (!drawableLod) {
                continue;
            }
            const bool completeHeightGrid = grid.columns != 0 && grid.rows != 0
                && uint64_t(grid.columns) * grid.rows == patch.occlusion->heights.size();
            if (!completeHeightGrid || !std::isfinite(grid.cellSize) || grid.cellSize <= 0) {
                continue;
            }

            // 行列の端のセル番号を原点へ加えてもオーバーフローしないことを確認する。
            if (grid.originX > UINT32_MAX - (grid.columns - 1) || grid.originZ > UINT32_MAX - (grid.rows - 1)) {
                continue;
            }
            candidates[lod].push_back({&input, &patch, lod});
        }
    }
    // 遠方の粗い実形状を先に処理する。予算超過は遮蔽不足になるだけで可視物を消さない。
    // Fixed LOD buckets retain insertion order within each priority.
    size_t triangleBudget = 100000;
    const auto view = ctx.camera.GetViewMatrix();
    const auto projection = MakeJitteredProjection(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    const auto inverseView = math::Matrix4::Inverse(view);
    for (auto lod = candidates.rbegin(); lod != candidates.rend(); ++lod) {
        for (const auto& candidate : *lod) {
            const auto& patch = *candidate.patch;
            const auto& geometry = *patch.occlusion;
            const auto& indices = geometry.indices[candidate.lod];
            const auto& grid = patch.gpuPatch;
            if (!grid.columns || !grid.rows) {
                continue;
            }
            const auto& world = candidate.input->constants.worldMatrix;
            if (indices.size() / 3 <= triangleBudget
                && RasterTerrainKernel(ctx, patch, world, indices, view, projection, inverseView)) {
                triangleBudget -= indices.size() / 3;
                if (!triangleBudget) {
                    return;
                }
                continue;
            }
            const auto position = [&](uint16_t index) {
                const auto point = world * math::Vector4{float(grid.originX + index % grid.columns) * grid.cellSize,
                    geometry.heights[index], float(grid.originZ + index / grid.columns) * grid.cellSize, 1};
                return math::Vector3{point.x, point.y, point.z};
            };
            for (size_t i = 0; i + 2 < indices.size() && triangleBudget; i += 3, --triangleBudget) {
                if (indices[i] >= geometry.heights.size() || indices[i + 1] >= geometry.heights.size()
                    || indices[i + 2] >= geometry.heights.size()) {
                    continue;
                }
                if (i + 5 < indices.size() && triangleBudget > 1 && indices[i + 3] == indices[i + 2]
                    && indices[i + 4] == indices[i + 1] && indices[i + 5] < geometry.heights.size()) {
                    ctx.occlusionCuller->RasterQuad(position(indices[i + 1]), position(indices[i + 5]),
                        position(indices[i + 2]), position(indices[i]));
                    i += 3;
                    --triangleBudget;
                    continue;
                }
                ctx.occlusionCuller->RasterTriangle(position(indices[i]), position(indices[i + 1]), position(indices[i + 2]));
            }
            if (!triangleBudget) {
                return;
            }
        }
    }
}

} // namespace fbzz::renderer
