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
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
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
/// 画面 (深度画像) 上の 1 点。誤差を減らすために double で持つ。
struct ScreenPoint {
    double x, y;
};

/// 辺 ab に対する点 p の位置を表す値 (外積)。符号で、辺の左右のどちら側かが分かる。三角形の面積の符号にも使う。
double EdgeFunction(const ScreenPoint& a, const ScreenPoint& b, const ScreenPoint& p)
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

/// RasterTerrainKernel への入力。パッチと、その描画に使う行列・インデックスをまとめる。
struct KernelInput {
    const RenderTerrainPatch& patch;     ///< 書き込むパッチ。
    const math::Matrix4& world;          ///< 地形のワールド行列。
    std::span<const uint16_t> indices;   ///< 調べる LOD のインデックス列。
    const math::Matrix4& view;           ///< ビュー行列。
    const math::Matrix4& projection;     ///< ジッター込みの射影行列。
    const math::Matrix4& inverseView;    ///< ビュー行列の逆行列。
};

/// 格子の点を深度画像上へ投影した結果の作業領域。スレッドごとに持ち、容量だけを使い回す (毎回メモリを確保し直さない)。中身は毎回捨てる。
struct GridProjection {
    const TerrainGpuPatch& grid;          ///< 高さ格子の位置と大きさ。
    const std::vector<float>& heights;    ///< ローカル高さサンプル [m]。
    math::Matrix4 worldView;              ///< ワールド → ビュー空間の行列。
    const math::Matrix4& projection;      ///< 射影行列。
    float nearZ;                          ///< カメラのニアクリップ距離。
    std::vector<ScreenPoint>& points;     ///< 投影した点。
    std::vector<uint8_t>& projected;      ///< 点を投影済みか (1 なら points が有効)。
    float farthest = 0;                   ///< 投影した点のビュー空間での最も遠い距離。

    /// 格子の点 i を、ワールド空間→ビュー空間→クリップ空間へ変換し、深度画像上の位置へ投影する。カメラの手前側や後ろ側にある点は、投影できないので失敗にする。
    bool Project(size_t i)
    {
        if (i >= heights.size()) {
            return false;
        }
        if (projected[i]) {
            return true;
        }
        const auto position = worldView * math::Vector4{float(grid.originX + i % grid.columns) * grid.cellSize,
            heights[i], float(grid.originZ + i / grid.columns) * grid.cellSize, 1};
        const auto clip = projection * position;
        if (!std::isfinite(position.z) || position.z <= nearZ || !std::isfinite(clip.w) || clip.w <= 0) {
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
    }
};

/// 格子の外周の点を、一周する順に並べる。
void CollectGridBoundary(const TerrainGpuPatch& grid, std::vector<uint32_t>& boundary)
{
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
}

/// 画面全体の矩形から出発し、外周の各辺で順に切り取っていくと、区画の内側の凸な多角形が残る。結果は polygon へ入れる。
/// 切り取る線は、辺の長さの 1% だけ内側へずらし、境界ぎりぎりの未被覆セルを避ける。外周の点が投影できていない、または多角形が崩れたら false。
bool ClipScreenToBoundary(const GridProjection& grid, const std::vector<uint32_t>& boundary,
    std::vector<ScreenPoint>& polygon, std::vector<ScreenPoint>& clipped)
{
    polygon = {{0,0},{double(OcclusionCuller::kWidth),0},
        {double(OcclusionCuller::kWidth),double(OcclusionCuller::kHeight)},{0,double(OcclusionCuller::kHeight)}};
    for (size_t i = 0; i < boundary.size(); ++i) {
        if (!grid.projected[boundary[i]] || !grid.projected[boundary[(i + 1) % boundary.size()]]) {
            return false;
        }
        const auto a = grid.points[boundary[i]], b = grid.points[boundary[(i + 1) % boundary.size()]];
        const double inset = 0.01 * (std::abs(b.x - a.x) + std::abs(b.y - a.y));
        clipped.clear();
        for (size_t j = 0; j < polygon.size(); ++j) {
            const auto p = polygon[j], q = polygon[(j + 1) % polygon.size()];
            const double dp = EdgeFunction(a, b, p) - inset, dq = EdgeFunction(a, b, q) - inset;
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
    return true;
}

/// 多角形の重心を中心に、多角形へ収まる軸平行の矩形 (半幅 halfX・半高 halfY) を求める。小さすぎる (1 セル未満) 矩形は false。
/// 重心と外接矩形から出発し、中心を保ったまま多角形に収まる最大の矩形の大きさ (scale) を、各辺との距離から求める。
bool FitInscribedRect(const std::vector<ScreenPoint>& polygon, ScreenPoint& center, double& halfX, double& halfY)
{
    center = {};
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
    halfX = (maxX - minX) * 0.5;
    halfY = (maxY - minY) * 0.5;
    double scale = 1;
    for (size_t i = 0; i < polygon.size(); ++i) {
        const auto a = polygon[i], b = polygon[(i + 1) % polygon.size()];
        const double reach = std::abs(b.x - a.x) * halfY + std::abs(b.y - a.y) * halfX;
        if (reach > 0) {
            scale = std::min(scale, std::max(0.0, EdgeFunction(a, b, center) / reach));
        }
    }
    // 矩形を少し (2%) 小さくして、境界との誤差を避ける。
    halfX *= scale * 0.98;
    halfY *= scale * 0.98;
    return halfX >= 1 && halfY >= 1;
}

/// 区画の三角形がすべて、画面上で同じ向き (正面向き) であることを確かめる。裏向きや潰れた三角形があれば、安全のために false。
bool AllTrianglesFrontFacing(GridProjection& grid, std::span<const uint16_t> indices)
{
    for (size_t i = 0; i < indices.size(); i += 3) {
        if (!grid.Project(indices[i]) || !grid.Project(indices[i + 1]) || !grid.Project(indices[i + 2])
            || EdgeFunction(grid.points[indices[i]], grid.points[indices[i + 1]], grid.points[indices[i + 2]]) <= 1.0e-8) {
            return false;
        }
    }
    return true;
}

/// 深度画像上の矩形を、遮蔽器へ四角形として書き込む。矩形を置く深度は、区画のどの点よりも遠くにして、手前の面を隠さないようにする。
/// 0.05 と距離の 1/100000 は、数値誤差の余裕。
void RasterFarRect(const ViewVisibility& visibility, const KernelInput& in, float farthest, const ScreenPoint& center, double halfX, double halfY)
{
    const auto& projection = in.projection;
    const double planeZ = farthest + 0.05 + farthest * 0.00001;
    const double planeW = projection.m[3][2] * planeZ + projection.m[3][3];
    // 深度画像上の点を、決めた深度の平面上のワールド座標へ戻す。
    const auto unproject = [&](double x, double y) {
        // far の NDC 深度を逆投影すると精度を失うため、既知の view-Z の平面を直接解く。
        const double px = ((x * 2 / OcclusionCuller::kWidth - 1) * planeW
            - projection.m[0][2] * planeZ - projection.m[0][3]) / projection.m[0][0];
        const double py = ((1 - y * 2 / OcclusionCuller::kHeight) * planeW
            - projection.m[1][2] * planeZ - projection.m[1][3]) / projection.m[1][1];
        const auto p = in.inverseView * math::Vector4{float(px), float(py), float(planeZ), 1};
        return math::Vector3{p.x, p.y, p.z};
    };
    visibility.occlusion.occlusionCuller->RasterQuad(unproject(center.x - halfX, center.y + halfY), unproject(center.x - halfX, center.y - halfY),
        unproject(center.x + halfX, center.y - halfY), unproject(center.x + halfX, center.y + halfY));
}

/// @note 穴のないパッチの全表面が正面を向く場合だけ、投影境界の kernel 内にある矩形を使う。
/// @note 矩形の深度は全表面より遠い。内部 tessellation の継ぎ目に生じる未被覆セルを遮蔽漏れにしない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Underestimated coverage.
bool RasterTerrainKernel(const ViewVisibility& visibility, const KernelInput& in)
{
    // 地形の区画 (パッチ) を、CPU の遮蔽用の深度画像へ「大きな 1 枚の四角形」として書き込む。成功したら真を返す。
    // 区画の三角形をすべて書くより速く済むが、地形の継ぎ目に隙間が出る恐れがあるので、画面に投影した区画の内側に収まる矩形だけを、全体より遠い深度で書く。
    // そのため、隠れていない物を隠してしまう (遮蔽漏れ) ことは起きない。穴のない、すべて正面を向く区画にだけ使える。
    // 区画が規則正しい格子 (列と行) で、LOD0 のインデックス数が格子と一致するかを確かめる。高さの数も格子と一致する必要がある。
    const auto& grid = in.patch.gpuPatch;
    if (grid.columns < 2 || grid.rows < 2 || in.patch.indexCountLOD[0] != (grid.columns - 1) * (grid.rows - 1) * 6u) {
        return false;
    }
    const auto& heights = in.patch.occlusion->heights;
    if (heights.size() != size_t(grid.columns) * grid.rows
        || !HasFullTerrainTopology(*in.patch.occlusion, grid, in.indices)) {
        return false;
    }
    // CPU 作業領域は容量だけを再利用し、ビューや LOD の投影結果は毎回捨てる。
    thread_local std::vector<ScreenPoint> points;
    thread_local std::vector<uint8_t> projected;
    points.resize(heights.size());
    projected.assign(heights.size(), 0);
    GridProjection gridProjection{grid, heights, in.view * in.world, in.projection, visibility.core.GetCamera().m_near, points, projected};
    if (in.indices.empty() || in.indices.size() % 3 || !AllTrianglesFrontFacing(gridProjection, in.indices)) {
        return false;
    }
    thread_local std::vector<uint32_t> boundary;
    thread_local std::vector<ScreenPoint> polygon, clipped;
    CollectGridBoundary(grid, boundary);
    ScreenPoint center{};
    double halfX = 0, halfY = 0;
    if (!ClipScreenToBoundary(gridProjection, boundary, polygon, clipped) || !FitInscribedRect(polygon, center, halfX, halfY)) {
        return false;
    }
    RasterFarRect(visibility, in, gridProjection.farthest, center, halfX, halfY);
    return true;
}

/// 区画ごとに記録する、描く LOD と元の地形。
struct TerrainCandidate {
    const RenderTerrainInput* input; ///< 候補のパッチを持つ地形。
    const RenderTerrainPatch* patch; ///< 候補のパッチ。
    int lod; ///< 描く LOD。
};

/// 地形のワールド行列が、平行移動・回転・拡大だけで、数値が有限かを返す。
bool IsFiniteAffine(const math::Matrix4& world)
{
    bool affine = world.m[3][0] == 0 && world.m[3][1] == 0 && world.m[3][2] == 0 && world.m[3][3] == 1;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            affine = affine && std::isfinite(world.m[row][col]);
        }
    }
    return affine;
}

/// 選んだ LOD のパッチが、遮蔽用に書き込める状態かを返す。
/// 実際に描画する LOD の GPU バッファと、CPU 側の三角形 (遮蔽用) が一致しないと、実際の描画と深度がずれる。高さの格子が完全で、1 セルの大きさが有効で、整数が桁あふれしないことも確かめる。
bool IsOcclusionDrawablePatch(const ViewVisibility& visibility, const RenderTerrainPatch& patch, int lod)
{
    const auto& indices = patch.occlusion->indices[lod];
    const auto& grid = patch.gpuPatch;
    const bool drawableLod = HasTerrainBuffer(visibility.core.Resources(), patch.indexBufferLOD[lod])
        && !indices.empty() && indices.size() % 3 == 0 && indices.size() == patch.indexCountLOD[lod];
    const bool completeHeightGrid = grid.columns != 0 && grid.rows != 0
        && uint64_t(grid.columns) * grid.rows == patch.occlusion->heights.size();
    return drawableLod && completeHeightGrid && std::isfinite(grid.cellSize) && grid.cellSize > 0
        && grid.originX <= UINT32_MAX - (grid.columns - 1) && grid.originZ <= UINT32_MAX - (grid.rows - 1);
}

/// 視錐台の外の区画や、遮蔽に使えない区画を除き、カメラの距離から LOD を選んで、LOD ごとの配列へ入れる。
std::array<std::vector<TerrainCandidate>, TERRAIN_LOD_STEPS.size()> CollectTerrainCandidates(const ViewVisibility& visibility)
{
    std::array<std::vector<TerrainCandidate>, TERRAIN_LOD_STEPS.size()> candidates;
    for (const auto& input : visibility.core.PassInputs().renderInputs->View().terrains) {
        if (input.layer >= 32 || (visibility.core.CullingMask() & (1u << input.layer)) == 0) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        if (!IsFiniteAffine(world)) {
            continue;
        }
        for (const auto& patch : input.patches) {
            if (!patch.occlusion || !HasTerrainBuffer(visibility.core.Resources(), patch.vertexBuffer)
                || (visibility.culling.frustumCullingEnabled && visibility.culling.cullingView.frustum
                    && !IsTerrainChunkVisible(*visibility.culling.cullingView.frustum, world, patch.aabbMin, patch.aabbMax))) {
                continue;
            }
            const int lod = terrain_lod_detail::SelectTerrainLOD(input, patch, visibility.core.GetCamera().m_position);
            if (IsOcclusionDrawablePatch(visibility, patch, lod)) {
                candidates[lod].push_back({&input, &patch, lod});
            }
        }
    }
    return candidates;
}

/// パッチの三角形を 1 つずつ書く。隣り合う 2 つの三角形が、同じ四角形を構成しているときは、まとめて四角形として書き、予算を節約する。
void RasterPatchTriangles(const ViewVisibility& visibility, const TerrainCandidate& candidate, size_t& triangleBudget)
{
    const auto& geometry = *candidate.patch->occlusion;
    const auto& indices = geometry.indices[candidate.lod];
    const auto& grid = candidate.patch->gpuPatch;
    const auto& world = candidate.input->constants.worldMatrix;
    // 格子の点の番号から、ワールド空間の位置を求める関数。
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
            visibility.occlusion.occlusionCuller->RasterQuad(position(indices[i + 1]), position(indices[i + 5]),
                position(indices[i + 2]), position(indices[i]));
            i += 3;
            --triangleBudget;
            continue;
        }
        visibility.occlusion.occlusionCuller->RasterTriangle(position(indices[i]), position(indices[i + 1]), position(indices[i + 2]));
    }
}
} // namespace

void RasterTerrainOccluders(const ViewVisibility& visibility)
{
    // 地形を、CPU の遮蔽用の深度画像へ書き込む。後でメッシュが手前の地形に隠れているかの判定に使われる。ビューの準備 (PrepareViewOcclusion) の中で呼ばれる。
    if (!visibility.core.PassInputs().renderInputs || !visibility.occlusion.occlusionCuller || !visibility.culling.occlusionCullingEnabled || visibility.plan.IsWireframe()) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::Terrain");
    // 高さの場 (HeightField) として一括で書き込めたら、ここで終わる。書けない場合は、区画ごとの方式へ進む。
    if (RasterTerrainHeightField(visibility)) {
        return;
    }
    const auto candidates = CollectTerrainCandidates(visibility);
    // 遠方の粗い実形状を先に処理する。予算超過は遮蔽不足になるだけで可視物を消さない。
    // 書き込む三角形の上限。遠くて粗い LOD の物から先に書き、上限に達したら打ち切る。足りなくなるのは遮蔽が弱くなるだけで、見える物を消すことはない。
    size_t triangleBudget = 100000;
    // カメラの行列を用意する。続いて、候補を順に、まず矩形 1 枚で書く方式 (RasterTerrainKernel) を試し、使えなければ三角形を 1 つずつ書く。
    const auto view = visibility.core.GetCamera().GetViewMatrix();
    const auto projection = MakeJitteredProjection(visibility.core.GetCamera(), visibility.core.Layout().taaJitterNdcX, visibility.core.Layout().taaJitterNdcY);
    const auto inverseView = math::Matrix4::Inverse(view);
    for (auto lod = candidates.rbegin(); lod != candidates.rend(); ++lod) {
        for (const auto& candidate : *lod) {
            const auto& patch = *candidate.patch;
            const auto& indices = patch.occlusion->indices[candidate.lod];
            if (!patch.gpuPatch.columns || !patch.gpuPatch.rows) {
                continue;
            }
            const auto& world = candidate.input->constants.worldMatrix;
            if (indices.size() / 3 <= triangleBudget
                && RasterTerrainKernel(visibility, {patch, world, indices, view, projection, inverseView})) {
                triangleBudget -= indices.size() / 3;
                if (!triangleBudget) {
                    return;
                }
                continue;
            }
            RasterPatchTriangles(visibility, candidate, triangleBudget);
            if (!triangleBudget) {
                return;
            }
        }
    }
}

} // namespace fbzz::renderer
