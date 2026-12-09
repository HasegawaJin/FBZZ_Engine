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
    // カメラの近クリップ面 (これより手前は描かれない面) の範囲が、地形の表面より確実に上にあるかを調べる。上にあれば、カメラは地形の中に潜っていないので、地形を遮蔽物として使ってよい。
    // 近クリップ面の XZ の範囲に重なる地形の三角形をすべて調べ、その高さの最大値より、近クリップ面の最下点が上かを返す。調べきれないときは、安全側として偽を返す。
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainNear");
    const auto camera = ctx.camera.m_position;
    // 地形全体の最も高い所より上にあるなら、細かく調べる必要はない。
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
            // インデックスの i 番目からの三角形を、近クリップ面の XZ の範囲で切り取り (多角形クリッピング)、残った部分の最大の高さを maximum へ反映する。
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
                // 範囲の 4 辺 (X の下限・上限、Z の下限・上限) で順に切り取る。各辺について、内側の点と、辺をまたぐ線分の交点を残す。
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
            // 穴のない LOD0 は、1 セルが 2 つの三角形 (インデックス 6 個) で並んでいるので、近クリップ面と重なるセルだけを調べる。それ以外の LOD は、すべての三角形を調べる。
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

/// @note 連続した高さ場の上から列 (高さの柱) の中へ入る視線は、列より手前で必ず実際の地表を横切る。穴・段差・近クリップ面との交差は、この性質が成り立たないので、証明の対象にしない。
/// @see https://www.pbr-book.org/4ed/Shapes/Basic_Shape_Interface Conservative bounds must enclose the represented surface.
bool RasterTerrainHeightField(RenderPassContext& ctx)
{
    // 平行投影 (正射影) では視線が平行で、1 点から広がらないので、ここで使う証明が成り立たない。使わず偽を返す。
    // TerrainHeightFieldProof が作る「列の木構造」を、カメラに近い側から順に調べ、見えている列だけを箱として書く。三角形を 1 つずつ書くより少ない処理で済む。
    // 正投影の平行レイは camera を共通始点とする領域進入の証明を満たさない。
    if (IsOrthographicProjection(ctx.camera.m_projection)) {
        return false;
    }
    // 列の木構造 (地形の証明) を作る。スレッドごとの変数に持って、毎フレームのメモリ確保を減らす。作れなければ偽を返す。
    thread_local TerrainHeightFieldProof proof;
    if (!proof.Build(ctx)) {
        return false;
    }
    const auto projection = MakeJitteredProjection(ctx.camera,ctx.taaJitterNdcX,ctx.taaJitterNdcY);
    const auto view = ctx.camera.GetViewMatrix();
    const auto inverseView = math::Matrix4::Inverse(view);
    // 近クリップ面の 4 隅をワールド空間へ戻し、範囲の最小値・最大値を求める。両側へ 0.01 [m] ずつ余白を足す。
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
    // カメラが、地形全体の XZ の範囲の中にあるかを調べる。外にあるなら、カメラが地形より高い位置にある場合だけ書き込む。中にあるなら、近クリップ面が地形より上にあることを確かめてから書く。
    const bool inside = camera.x >= proof.Low().x && camera.x <= proof.High().x && camera.z >= proof.Low().z && camera.z <= proof.High().z;
    if ((!inside && (nearLow.y <= proof.High().y + 0.01f || camera.y <= proof.High().y + 0.01f))
        || (inside && !NearPlaneAboveTerrainHeightField(ctx,proof,nearLow,nearHigh))) {
        return true;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainRaster");
    // 箱のうち、カメラ側を向く面 (カメラが面の外側にある面) だけを書く。判定が不確実な箱は、両方の面を残す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_rasterizer_desc FrontCounterClockwise and back-face culling.
    // 面ごとの選択に使う許容誤差。float の最小の差 (イプシロン) の 64 倍。
    constexpr double VIEW_TOLERANCE = 64.0 * std::numeric_limits<float>::epsilon();
    // 面ごとの選択が使えるかを確かめる。射影行列とビュー行列が通常の透視投影の形で、数値が有限で、ビュー行列が回転だけ (正規直交で、向きが反転していない) のときだけ使う。条件に合わなければ、すべての面を書く。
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
    // カメラの位置 (眼点) の取りうる範囲を、軸ごとに求める。カメラの位置の 2 通りの求め方の差と、丸め誤差の余裕を含める。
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
            // カメラの位置と、ビュー行列から求めた眼点の差、および列の座標の丸めを、範囲に含める。
            const double margin = VIEW_TOLERANCE * std::max({1.0,std::abs(double(position[axis])),std::abs(inverseEye),
                std::abs(double(low[axis])),std::abs(double(high[axis]))});
            eyeLow[axis] = std::nextafter(std::min(double(position[axis]),inverseEye) - margin,-std::numeric_limits<double>::infinity());
            eyeHigh[axis] = std::nextafter(std::max(double(position[axis]),inverseEye) + margin,std::numeric_limits<double>::infinity());
        }
    }
    // 列の箱 1 つを書き込む。カメラが地形の外にあるときは、カメラから見て地形の最高点の陰になる分だけ箱の下側を切り、箱を小さくして安全側にする。そのあと、カメラ側を向く面だけを書く。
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
    // 列の木構造の節を、再帰で調べる。視錐台の外の節と、すでに隠れている節は飛ばし、カメラに近い子から先に調べる。
    const auto visit = [&](auto&& self, uint32_t index) -> void {
        const auto& node = proof.Nodes()[index];
        const auto& box = node.bounds;
        // どの列も地形の最小の高さを共有する。下面が上面より上になった (箱が裏返った) 節には、描ける列が無い。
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
        // 遠くて起伏の小さい節は、列を 1 つずつ書かずに、最も低い上面までの 1 つの箱として書く。距離が節の幅の 3 倍より遠く、高さの差が距離の 0.5% 以下のときだけ使い、大きな谷を塞ぐことは避ける。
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
        // 葉 (列を直接持つ節) なら、列の箱を 1 つずつ書く。内部の節なら、子を調べる。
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
