/// @file    TerrainHeightFieldRaster.cpp
/// @brief   証明済みの地形の高さ場を、遮蔽カリング用の深度バッファへ箱として描く。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainHeightFieldRaster.hpp"
#include "TerrainHeightFieldProof.hpp"
#include "TerrainLodSelection.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace fbzz::renderer {

namespace {
bool NearPlaneAboveTerrainHeightField(RenderPassContext& ctx, const TerrainHeightFieldProof& proof,
    const math::Vector3& nearLow, const math::Vector3& nearHigh)
{
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainNear");
    const auto camera = ctx.camera.m_position;
    if (nearLow.y > proof.High().y + 0.01f) {
        return true;
    }
    double maximum = -std::numeric_limits<double>::infinity();
    for (const auto& input : ctx.renderInputs->View().terrains) {
        if (input.layer >= 32 || !(ctx.cullingMask & (1u << input.layer))) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        for (const auto& patch : input.patches) {
            const auto& g = patch.gpuPatch;
            if (float(g.originX) * g.cellSize + world.m[0][3] > nearHigh.x
                || float(g.originX + g.columns - 1) * g.cellSize + world.m[0][3] < nearLow.x
                || float(g.originZ) * g.cellSize + world.m[2][3] > nearHigh.z
                || float(g.originZ + g.rows - 1) * g.cellSize + world.m[2][3] < nearLow.z) {
                continue;
            }
            const auto& geometry = *patch.occlusion;
            const int lod = terrain_lod_detail::SelectTerrainLOD(input,patch,camera);
            const auto& indices = geometry.indices[lod];
            const auto triangle = [&](size_t i) {
                if (i + 2 >= indices.size()) {
                    return false;
                }
                struct NearPoint {
                    double x, y, z;
                };
                std::array<NearPoint, 8> polygon{}, clipped{};
                size_t count = 3;
                for (size_t v = 0; v < 3; ++v) {
                    const auto index = indices[i + v];
                    if (index >= geometry.heights.size()) {
                        return false;
                    }
                    polygon[v] = {float(g.originX + index % g.columns) * g.cellSize + world.m[0][3],
                        geometry.heights[index] + world.m[1][3],float(g.originZ + index / g.columns) * g.cellSize + world.m[2][3]};
                }
                for (int plane = 0; plane < 4 && count; ++plane) {
                    size_t output = 0;
                    const auto distance = [&](const NearPoint& p) {
                        if (plane == 0) {
                            return p.x - nearLow.x;
                        }
                        if (plane == 1) {
                            return nearHigh.x - p.x;
                        }
                        if (plane == 2) {
                            return p.z - nearLow.z;
                        }
                        return nearHigh.z - p.z;
                    };
                    for (size_t v = 0; v < count; ++v) {
                        const auto a = polygon[v], b = polygon[(v + 1) % count];
                        const double da = distance(a), db = distance(b);
                        if (da >= 0) {
                            if (output == clipped.size()) {
                                return false;
                            }
                            clipped[output++] = a;
                        }
                        if ((da > 0 && db < 0) || (da < 0 && db > 0)) {
                            if (output == clipped.size()) {
                                return false;
                            }
                            const double t = da / (da - db);
                            clipped[output++] = {a.x + (b.x - a.x) * t,a.y + (b.y - a.y) * t,a.z + (b.z - a.z) * t};
                        }
                    }
                    count = output;
                    polygon = clipped;
                }
                for (size_t v = 0; v < count; ++v) {
                    maximum = std::max(maximum,polygon[v].y);
                }
                return true;
            };
            if (lod == 0) {
                // 穴のない LOD0 は row-major の 2 面/セル。near の footprint と交差するセルだけを調べる。
                const auto cell = [&](float value,float offset,uint32_t origin,uint32_t cells) {
                    return std::clamp(int(std::floor((double(value) - offset) / g.cellSize)) - int(origin),0,int(cells) - 1);
                };
                const int x0 = cell(nearLow.x,world.m[0][3],g.originX,g.columns - 1);
                const int x1 = cell(nearHigh.x,world.m[0][3],g.originX,g.columns - 1);
                const int z0 = cell(nearLow.z,world.m[2][3],g.originZ,g.rows - 1);
                const int z1 = cell(nearHigh.z,world.m[2][3],g.originZ,g.rows - 1);
                for (int z = z0; z <= z1; ++z) {
                    for (int x = x0; x <= x1; ++x) {
                        const size_t first = (size_t(z) * (g.columns - 1) + x) * 6;
                        if (!triangle(first) || !triangle(first + 3)) {
                            return false;
                        }
                    }
                }
            } else {
                for (size_t i = 0; i + 2 < indices.size(); i += 3) {
                    if (!triangle(i)) {
                        return false;
                    }
                }
            }
        }
    }
    return std::isfinite(maximum) && nearLow.y > maximum + 0.01;
}
} // namespace

/// @note 連続した高さ場の上から列内へ入るレイは、列より手前で実表面を横切る。穴・段差・near 交差は証明しない。
/// @see https://www.pbr-book.org/4ed/Shapes/Basic_Shape_Interface Conservative bounds must enclose the represented surface.
bool RasterTerrainHeightField(RenderPassContext& ctx)
{
    // 正投影の平行レイは camera を共通始点とする領域進入の証明を満たさない。
    if (IsOrthographicProjection(ctx.camera.m_projection)) {
        return false;
    }
    thread_local TerrainHeightFieldProof proof;
    if (!proof.Build(ctx)) {
        return false;
    }
    const auto projection = MakeJitteredProjection(ctx.camera,ctx.taaJitterNdcX,ctx.taaJitterNdcY);
    const auto view = ctx.camera.GetViewMatrix();
    const auto inverseView = math::Matrix4::Inverse(view);
    math::Vector3 nearLow{INFINITY,INFINITY,INFINITY}, nearHigh{-INFINITY,-INFINITY,-INFINITY};
    const float nearZ = ctx.camera.m_near, nearW = projection.m[3][2] * nearZ + projection.m[3][3];
    for (int corner = 0; corner < 4; ++corner) {
        const auto p = inverseView * math::Vector4{(((corner & 1) ? 1.0f : -1.0f) * nearW - projection.m[0][2] * nearZ - projection.m[0][3]) / projection.m[0][0],
            (((corner & 2) ? 1.0f : -1.0f) * nearW - projection.m[1][2] * nearZ - projection.m[1][3]) / projection.m[1][1],nearZ,1};
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            return true;
        }
        nearLow = {std::min(nearLow.x,p.x - 0.01f),std::min(nearLow.y,p.y - 0.01f),std::min(nearLow.z,p.z - 0.01f)};
        nearHigh = {std::max(nearHigh.x,p.x + 0.01f),std::max(nearHigh.y,p.y + 0.01f),std::max(nearHigh.z,p.z + 0.01f)};
    }
    const auto camera = ctx.camera.m_position;
    const bool inside = camera.x >= proof.Low().x && camera.x <= proof.High().x && camera.z >= proof.Low().z && camera.z <= proof.High().z;
    if ((!inside && (nearLow.y <= proof.High().y + 0.01f || camera.y <= proof.High().y + 0.01f))
        || (inside && !NearPlaneAboveTerrainHeightField(ctx,proof,nearLow,nearHigh))) {
        return true;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainRaster");
    // 透視の外向き面は眼点が面の外側にある場合だけ表面。不確実な境界面は両方残す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_rasterizer_desc FrontCounterClockwise and back-face culling.
    constexpr double VIEW_TOLERANCE = 64.0 * std::numeric_limits<float>::epsilon();
    bool selectFaces = !IsOrthographicProjection(ctx.camera.m_projection)
        && ctx.camera.m_near > 0 && ctx.camera.m_far > ctx.camera.m_near
        && projection.m[0][0] > 0 && projection.m[1][1] > 0
        && projection.m[0][1] == 0 && projection.m[0][3] == 0
        && projection.m[1][0] == 0 && projection.m[1][3] == 0
        && projection.m[2][0] == 0 && projection.m[2][1] == 0
        && projection.m[2][2] > 0 && projection.m[2][3] < 0
        && projection.m[3][0] == 0 && projection.m[3][1] == 0
        && projection.m[3][2] == 1 && projection.m[3][3] == 0
        && view.m[3][0] == 0 && view.m[3][1] == 0 && view.m[3][2] == 0 && view.m[3][3] == 1
        && std::abs(inverseView.m[3][0]) <= VIEW_TOLERANCE && std::abs(inverseView.m[3][1]) <= VIEW_TOLERANCE
        && std::abs(inverseView.m[3][2]) <= VIEW_TOLERANCE && std::abs(inverseView.m[3][3] - 1) <= VIEW_TOLERANCE;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            selectFaces = selectFaces && std::isfinite(view.m[r][c])
                && std::isfinite(inverseView.m[r][c]) && std::isfinite(projection.m[r][c]);
        }
    }
    if (selectFaces) {
        for (int a = 0; a < 3; ++a) {
            for (int b = a; b < 3; ++b) {
                double dot = 0;
                for (int c = 0; c < 3; ++c) {
                    dot += double(view.m[a][c]) * view.m[b][c];
                }
                if (std::abs(dot - (a == b ? 1.0 : 0.0)) > VIEW_TOLERANCE) {
                    selectFaces = false;
                }
            }
        }
        const double determinant = double(view.m[0][0]) * (double(view.m[1][1]) * view.m[2][2] - double(view.m[1][2]) * view.m[2][1])
            - double(view.m[0][1]) * (double(view.m[1][0]) * view.m[2][2] - double(view.m[1][2]) * view.m[2][0])
            + double(view.m[0][2]) * (double(view.m[1][0]) * view.m[2][1] - double(view.m[1][1]) * view.m[2][0]);
        selectFaces = selectFaces && determinant > 0;
    }
    std::array<double,3> eyeLow{}, eyeHigh{};
    if (selectFaces) {
        const auto& bounds = proof.Nodes()[0].bounds;
        const std::array<float,3> position{camera.x,camera.y,camera.z};
        const std::array<float,3> low{bounds.low.x,bounds.low.y,bounds.low.z}, high{bounds.high.x,bounds.high.y,bounds.high.z};
        for (size_t axis = 0; axis < 3; ++axis) {
            const double inverseEye = double(inverseView.m[axis][3]) / inverseView.m[3][3];
            if (!std::isfinite(position[axis]) || !std::isfinite(inverseEye)
                || !std::isfinite(low[axis]) || !std::isfinite(high[axis]) || low[axis] > high[axis]) {
                selectFaces = false;
                break;
            }
            // Camera と float View の眼点差、および列座標の丸めをビューごとの外向き区間へ含める。
            const double margin = VIEW_TOLERANCE * std::max({1.0,std::abs(double(position[axis])),std::abs(inverseEye),
                std::abs(double(low[axis])),std::abs(double(high[axis]))});
            eyeLow[axis] = std::nextafter(std::min(double(position[axis]),inverseEye) - margin,-std::numeric_limits<double>::infinity());
            eyeHigh[axis] = std::nextafter(std::max(double(position[axis]),inverseEye) + margin,std::numeric_limits<double>::infinity());
        }
    }
    const auto draw = [&](TerrainVolume box) {
        if (!inside) {
            float ratio = 0;
            if (camera.x < proof.Low().x) {
                ratio = std::max(ratio,(proof.Low().x - camera.x) / (box.low.x - camera.x));
            }
            if (camera.x > proof.High().x) {
                ratio = std::max(ratio,(camera.x - proof.High().x) / (camera.x - box.high.x));
            }
            if (camera.z < proof.Low().z) {
                ratio = std::max(ratio,(proof.Low().z - camera.z) / (box.low.z - camera.z));
            }
            if (camera.z > proof.High().z) {
                ratio = std::max(ratio,(camera.z - proof.High().z) / (camera.z - box.high.z));
            }
            if (ratio > 0) {
                box.low.y = std::max(box.low.y,camera.y - (camera.y - proof.High().y - 0.02f) / ratio);
            }
        }
        if (box.low.y > box.high.y) {
            return;
        }
        const auto& a = box.low;
        const auto& b = box.high;
        const std::array<bool,6> visible{{!selectFaces || eyeLow[2] <= a.z,!selectFaces || eyeHigh[2] >= b.z,
            !selectFaces || eyeLow[0] <= a.x,!selectFaces || eyeHigh[0] >= b.x,
            !selectFaces || eyeLow[1] <= a.y,!selectFaces || eyeHigh[1] >= b.y}};
        uint8_t faceMask = 0;
        for (size_t index = 0; index < visible.size(); ++index) {
            if (visible[index]) {
                faceMask |= uint8_t(1u << index);
            }
        }
        ctx.occlusionCuller->RasterBox(box.low,box.high,faceMask);
    };
    const auto visit = [&](auto&& self, uint32_t index) -> void {
        const auto& node = proof.Nodes()[index];
        const auto& box = node.bounds;
        // All columns share the terrain minimum; an inverted union cannot contain a drawable column.
        if (box.low.y > box.high.y) {
            return;
        }
        if (ctx.frustumCullingEnabled && ctx.cameraFrustum
            && !ctx.cameraFrustum->IntersectsAABB((box.low + box.high) * 0.5f,(box.high - box.low) * 0.5f)) {
            return;
        }
        if (!ctx.occlusionCuller->TestAabb(box.low,box.high)) {
            return;
        }
        // 遠くて起伏の小さい節は最低上面までを描く。外接箱の最も高い面で谷を塞がない。
        if (node.fillsFootprint && node.lowestRoof > box.low.y) {
            const float dx = std::max({box.low.x - camera.x, 0.0f, camera.x - box.high.x});
            const float dz = std::max({box.low.z - camera.z, 0.0f, camera.z - box.high.z});
            const float distance = std::max(dx, dz);
            const float width = std::max(box.high.x - box.low.x, box.high.z - box.low.z);
            constexpr float MIN_DISTANCE_IN_WIDTHS = 3.0f;
            constexpr float MAX_RELATIVE_HEIGHT_LOSS = 0.005f;
            if (distance > MIN_DISTANCE_IN_WIDTHS * width
                && box.high.y - node.lowestRoof <= MAX_RELATIVE_HEIGHT_LOSS * distance) {
                TerrainVolume interior = box;
                interior.high.y = node.lowestRoof;
                draw(interior);
                return;
            }
        }
        if (node.count) {
            for (uint32_t i = node.first; i < node.first + node.count; ++i) {
                draw(proof.Volumes()[i].bounds);
            }
        } else {
            const auto distance = [&](uint32_t child) {
                const auto& b = proof.Nodes()[child].bounds;
                return ((b.low + b.high) * 0.5f - camera).LengthSq();
            };
            const bool leftFirst = distance(node.left) < distance(node.right);
            self(self,leftFirst ? node.left : node.right);
            self(self,leftFirst ? node.right : node.left);
        }
    };
    visit(visit,0);
    return true;
}

} // namespace fbzz::renderer
