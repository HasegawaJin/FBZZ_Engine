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
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace fbzz::renderer {

namespace {
/// 面ごとの選択に使う許容誤差。float の最小の差 (イプシロン) の 64 倍。
constexpr double VIEW_TOLERANCE = 64.0 * std::numeric_limits<float>::epsilon();

/// 近クリップ面を囲う XZ 軸平行の範囲 (ワールド空間、両側へ 0.01 [m] の余白つき)。
struct NearFootprint {
    math::Vector3 low;  ///< 範囲の最小点。
    math::Vector3 high; ///< 範囲の最大点。
};

/// 多角形クリッピングに使う倍精度の点。
struct NearPoint {
    double x, y, z;
};

/// 近クリップ面の範囲に重なる三角形を調べるときの、パッチ 1 枚分の入力。
struct NearPatchSource {
    const TerrainGpuPatch& gpu;               ///< パッチの高さ格子の位置と大きさ。
    const TerrainOcclusionGeometry& geometry; ///< 高さサンプルと LOD ごとのインデックス。
    const std::vector<uint16_t>& indices;     ///< 調べる LOD のインデックス列。
    float offsetX, offsetY, offsetZ;          ///< 地形のワールド平行移動 [m]。
};

/// 範囲の 4 辺 (0: X 下限、1: X 上限、2: Z 下限、3: Z 上限) からの、内側を正とする距離を返す。
double PlaneDistance(const NearPoint& p, int plane, const NearFootprint& footprint)
{
    if (plane == 0) {
        return p.x - footprint.low.x;
    }
    if (plane == 1) {
        return footprint.high.x - p.x;
    }
    if (plane == 2) {
        return p.z - footprint.low.z;
    }
    return footprint.high.z - p.z;
}

/// 多角形を範囲の 1 辺で切り取る。内側の点と、辺をまたぐ線分の交点を残す。
/// 頂点の置き場 (8 個) が足りなくなったら false を返す。
bool ClipPolygonByPlane(std::array<NearPoint, 8>& polygon, size_t& count, int plane, const NearFootprint& footprint)
{
    std::array<NearPoint, 8> clipped{};
    size_t output = 0;
    for (size_t v = 0; v < count; ++v) {
        const auto a = polygon[v], b = polygon[(v + 1) % count];
        const double da = PlaneDistance(a, plane, footprint), db = PlaneDistance(b, plane, footprint);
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
            clipped[output++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
        }
    }
    count = output;
    polygon = clipped;
    return true;
}

/// インデックスの i 番目からの三角形を、近クリップ面の XZ の範囲で切り取り (多角形クリッピング)、残った部分の最大の高さを maximum へ反映する。
/// インデックスが範囲外など、調べきれないときは false を返す。
bool AccumulateTriangleMaxHeight(const NearPatchSource& source, size_t i, const NearFootprint& footprint, double& maximum)
{
    const auto& g = source.gpu;
    if (i + 2 >= source.indices.size()) {
        return false;
    }
    std::array<NearPoint, 8> polygon{};
    size_t count = 3;
    for (size_t v = 0; v < 3; ++v) {
        const auto index = source.indices[i + v];
        if (index >= source.geometry.heights.size()) {
            return false;
        }
        polygon[v] = {float(g.originX + index % g.columns) * g.cellSize + source.offsetX,
            source.geometry.heights[index] + source.offsetY, float(g.originZ + index / g.columns) * g.cellSize + source.offsetZ};
    }
    // 範囲の 4 辺 (X の下限・上限、Z の下限・上限) で順に切り取る。
    for (int plane = 0; plane < 4 && count; ++plane) {
        if (!ClipPolygonByPlane(polygon, count, plane, footprint)) {
            return false;
        }
    }
    for (size_t v = 0; v < count; ++v) {
        maximum = std::max(maximum, polygon[v].y);
    }
    return true;
}

/// パッチの XZ の範囲が、近クリップ面の範囲と重なるかを返す。
bool PatchOverlapsFootprint(const TerrainGpuPatch& g, float offsetX, float offsetZ, const NearFootprint& footprint)
{
    return !(float(g.originX) * g.cellSize + offsetX > footprint.high.x
        || float(g.originX + g.columns - 1) * g.cellSize + offsetX < footprint.low.x
        || float(g.originZ) * g.cellSize + offsetZ > footprint.high.z
        || float(g.originZ + g.rows - 1) * g.cellSize + offsetZ < footprint.low.z);
}

/// ワールド座標の value が、パッチ内の何番目のセルに当たるかを [0, cells - 1] に丸めて返す。
int PatchCellIndex(const TerrainGpuPatch& g, float value, float offset, uint32_t origin, uint32_t cells)
{
    return std::clamp(int(std::floor((double(value) - offset) / g.cellSize)) - int(origin), 0, int(cells) - 1);
}

/// 1 枚のパッチについて、近クリップ面と重なる三角形の最大の高さを maximum へ反映する。調べきれなければ false。
/// 穴のない LOD0 は 1 セルが 2 つの三角形 (インデックス 6 個) で row-major に並ぶので、重なるセルだけを調べる。それ以外の LOD はすべての三角形を調べる。
bool AccumulatePatchMaxHeight(const NearPatchSource& source, int lod, const NearFootprint& footprint, double& maximum)
{
    const auto& g = source.gpu;
    if (lod != 0) {
        for (size_t i = 0; i + 2 < source.indices.size(); i += 3) {
            if (!AccumulateTriangleMaxHeight(source, i, footprint, maximum)) {
                return false;
            }
        }
        return true;
    }
    const int x0 = PatchCellIndex(g, footprint.low.x, source.offsetX, g.originX, g.columns - 1);
    const int x1 = PatchCellIndex(g, footprint.high.x, source.offsetX, g.originX, g.columns - 1);
    const int z0 = PatchCellIndex(g, footprint.low.z, source.offsetZ, g.originZ, g.rows - 1);
    const int z1 = PatchCellIndex(g, footprint.high.z, source.offsetZ, g.originZ, g.rows - 1);
    for (int z = z0; z <= z1; ++z) {
        for (int x = x0; x <= x1; ++x) {
            const size_t first = (size_t(z) * (g.columns - 1) + x) * 6;
            if (!AccumulateTriangleMaxHeight(source, first, footprint, maximum)
                || !AccumulateTriangleMaxHeight(source, first + 3, footprint, maximum)) {
                return false;
            }
        }
    }
    return true;
}

bool NearPlaneAboveTerrainHeightField(const ViewVisibility& visibility, const TerrainHeightFieldProof& proof, const NearFootprint& footprint)
{
    // カメラの近クリップ面 (これより手前は描かれない面) の範囲が、地形の表面より確実に上にあるかを調べる。上にあれば、カメラは地形の中に潜っていないので、地形を遮蔽物として使ってよい。
    // 近クリップ面の XZ の範囲に重なる地形の三角形をすべて調べ、その高さの最大値より、近クリップ面の最下点が上かを返す。調べきれないときは、安全側として偽を返す。
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainNear");
    const auto camera = visibility.core.GetCamera().m_position;
    // 地形全体の最も高い所より上にあるなら、細かく調べる必要はない。
    if (footprint.low.y > proof.High().y + 0.01f) {
        return true;
    }
    double maximum = -std::numeric_limits<double>::infinity();
    for (const auto& input : visibility.core.PassInputs().renderInputs->View().terrains) {
        if (input.layer >= 32 || !(visibility.core.CullingMask() & (1u << input.layer))) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        for (const auto& patch : input.patches) {
            if (!PatchOverlapsFootprint(patch.gpuPatch, world.m[0][3], world.m[2][3], footprint)) {
                continue;
            }
            // 距離に応じた LOD のインデックス列を使う。描画と同じ LOD を選ぶので、実際に描かれる形と一致する。
            const int lod = terrain_lod_detail::SelectTerrainLOD(input, patch, camera);
            const NearPatchSource source{patch.gpuPatch, *patch.occlusion, patch.occlusion->indices[lod],
                world.m[0][3], world.m[1][3], world.m[2][3]};
            if (!AccumulatePatchMaxHeight(source, lod, footprint, maximum)) {
                return false;
            }
        }
    }
    return std::isfinite(maximum) && footprint.low.y > maximum + 0.01;
}

/// 近クリップ面の 4 隅をワールド空間へ戻し、範囲の最小値・最大値を求める。両側へ 0.01 [m] ずつ余白を足す。
/// 4 隅のどれかが有限でなければ false を返す。
bool ComputeNearFootprint(const ViewVisibility& visibility, const math::Matrix4& projection, const math::Matrix4& inverseView, NearFootprint& out)
{
    out.low = {INFINITY, INFINITY, INFINITY};
    out.high = {-INFINITY, -INFINITY, -INFINITY};
    const float nearZ = visibility.core.GetCamera().m_near, nearW = projection.m[3][2] * nearZ + projection.m[3][3];
    for (int corner = 0; corner < 4; ++corner) {
        const auto p = inverseView * math::Vector4{(((corner & 1) ? 1.0f : -1.0f) * nearW - projection.m[0][2] * nearZ - projection.m[0][3]) / projection.m[0][0],
            (((corner & 2) ? 1.0f : -1.0f) * nearW - projection.m[1][2] * nearZ - projection.m[1][3]) / projection.m[1][1], nearZ, 1};
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            return false;
        }
        out.low = {std::min(out.low.x, p.x - 0.01f), std::min(out.low.y, p.y - 0.01f), std::min(out.low.z, p.z - 0.01f)};
        out.high = {std::max(out.high.x, p.x + 0.01f), std::max(out.high.y, p.y + 0.01f), std::max(out.high.z, p.z + 0.01f)};
    }
    return true;
}

/// 射影行列が、ずれ・傾きのない通常の透視投影の形かを返す (0 であるべき成分が 0 で、対角が正)。
bool IsStandardPerspective(const ViewVisibility& visibility, const math::Matrix4& projection)
{
    return visibility.core.GetCamera().m_near > 0 && visibility.core.GetCamera().m_far > visibility.core.GetCamera().m_near
        && projection.m[0][0] > 0 && projection.m[1][1] > 0
        && projection.m[0][1] == 0 && projection.m[0][3] == 0
        && projection.m[1][0] == 0 && projection.m[1][3] == 0
        && projection.m[2][0] == 0 && projection.m[2][1] == 0
        && projection.m[2][2] > 0 && projection.m[2][3] < 0
        && projection.m[3][0] == 0 && projection.m[3][1] == 0
        && projection.m[3][2] == 1 && projection.m[3][3] == 0;
}

/// ビュー行列とその逆行列が、平行移動と回転だけ (拡大縮小・反転なし) の剛体変換かを返す。
bool IsRigidView(const math::Matrix4& view, const math::Matrix4& inverseView)
{
    if (!(view.m[3][0] == 0 && view.m[3][1] == 0 && view.m[3][2] == 0 && view.m[3][3] == 1
            && std::abs(inverseView.m[3][0]) <= VIEW_TOLERANCE && std::abs(inverseView.m[3][1]) <= VIEW_TOLERANCE
            && std::abs(inverseView.m[3][2]) <= VIEW_TOLERANCE && std::abs(inverseView.m[3][3] - 1) <= VIEW_TOLERANCE)) {
        return false;
    }
    // 回転部分の 3 本の軸が、長さ 1 で互いに直交 (正規直交) していること。
    for (int a = 0; a < 3; ++a) {
        for (int b = a; b < 3; ++b) {
            double dot = 0;
            for (int c = 0; c < 3; ++c) {
                dot += double(view.m[a][c]) * view.m[b][c];
            }
            if (std::abs(dot - (a == b ? 1.0 : 0.0)) > VIEW_TOLERANCE) {
                return false;
            }
        }
    }
    // 行列式が正なら、向きが反転 (鏡像) していない。
    const double determinant = double(view.m[0][0]) * (double(view.m[1][1]) * view.m[2][2] - double(view.m[1][2]) * view.m[2][1])
        - double(view.m[0][1]) * (double(view.m[1][0]) * view.m[2][2] - double(view.m[1][2]) * view.m[2][0])
        + double(view.m[0][2]) * (double(view.m[1][0]) * view.m[2][1] - double(view.m[1][1]) * view.m[2][0]);
    return determinant > 0;
}

/// 3 つの行列の全成分が有限かを返す。
bool AllMatricesFinite(const math::Matrix4& view, const math::Matrix4& inverseView, const math::Matrix4& projection)
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (!std::isfinite(view.m[r][c]) || !std::isfinite(inverseView.m[r][c]) || !std::isfinite(projection.m[r][c])) {
                return false;
            }
        }
    }
    return true;
}

/// 面ごとの選択 (カメラ側を向く面だけを書く) が使えるかを確かめる。
/// 射影行列とビュー行列が通常の透視投影の形で、数値が有限で、ビュー行列が回転だけのときだけ使う。条件に合わなければ、すべての面を書く。
bool CanSelectFaces(const ViewVisibility& visibility, const math::Matrix4& projection, const math::Matrix4& view, const math::Matrix4& inverseView)
{
    return !IsOrthographicProjection(visibility.core.GetCamera().m_projection)
        && IsStandardPerspective(visibility, projection)
        && AllMatricesFinite(view, inverseView, projection)
        && IsRigidView(view, inverseView);
}

/// カメラの位置 (眼点) の取りうる範囲を、軸ごとに求める。カメラの位置の 2 通りの求め方の差と、丸め誤差の余裕を含める。
/// 値が有限でない・範囲が逆転しているなど、範囲を作れなければ false を返す。
bool ComputeEyeRange(const math::Vector3& camera, const TerrainVolume& bounds, const math::Matrix4& inverseView,
    std::array<double, 3>& eyeLow, std::array<double, 3>& eyeHigh)
{
    const std::array<float, 3> position{camera.x, camera.y, camera.z};
    const std::array<float, 3> low{bounds.low.x, bounds.low.y, bounds.low.z}, high{bounds.high.x, bounds.high.y, bounds.high.z};
    for (size_t axis = 0; axis < 3; ++axis) {
        const double inverseEye = double(inverseView.m[axis][3]) / inverseView.m[3][3];
        if (!std::isfinite(position[axis]) || !std::isfinite(inverseEye)
            || !std::isfinite(low[axis]) || !std::isfinite(high[axis]) || low[axis] > high[axis]) {
            return false;
        }
        // カメラの位置と、ビュー行列から求めた眼点の差、および列の座標の丸めを、範囲に含める。
        const double margin = VIEW_TOLERANCE * std::max({1.0, std::abs(double(position[axis])), std::abs(inverseEye),
            std::abs(double(low[axis])), std::abs(double(high[axis]))});
        eyeLow[axis] = std::nextafter(std::min(double(position[axis]), inverseEye) - margin, -std::numeric_limits<double>::infinity());
        eyeHigh[axis] = std::nextafter(std::max(double(position[axis]), inverseEye) + margin, std::numeric_limits<double>::infinity());
    }
    return true;
}

/// 証明済みの列の木をたどり、カメラ側を向く面だけを箱として書き込む作業の状態。
struct TerrainBoxRasterizer {
    const ViewVisibility& visibility;                 ///< 描画の文脈。occlusionCuller へ描き、視錐台を読む。
    const TerrainHeightFieldProof& proof;   ///< 列の木 (地形の証明)。
    math::Vector3 camera;                   ///< カメラの位置 (ワールド) [m]。
    bool inside = false;                    ///< カメラが地形全体の XZ の範囲の中にあるか。
    bool selectFaces = false;               ///< カメラ側を向く面だけを書くか。偽なら全 6 面を書く。
    std::array<double, 3> eyeLow{};         ///< 眼点の取りうる範囲の最小値 (軸ごと)。
    std::array<double, 3> eyeHigh{};        ///< 眼点の取りうる範囲の最大値 (軸ごと)。

    /// カメラが地形の外にあるとき、カメラから見て地形の最高点の陰になる分だけ箱の下側を切り、箱を小さくして安全側にする。
    void ClipBoxBelowHorizon(TerrainVolume& box) const
    {
        float ratio = 0;
        if (camera.x < proof.Low().x) {
            ratio = std::max(ratio, (proof.Low().x - camera.x) / (box.low.x - camera.x));
        }
        if (camera.x > proof.High().x) {
            ratio = std::max(ratio, (camera.x - proof.High().x) / (camera.x - box.high.x));
        }
        if (camera.z < proof.Low().z) {
            ratio = std::max(ratio, (proof.Low().z - camera.z) / (box.low.z - camera.z));
        }
        if (camera.z > proof.High().z) {
            ratio = std::max(ratio, (camera.z - proof.High().z) / (camera.z - box.high.z));
        }
        if (ratio > 0) {
            box.low.y = std::max(box.low.y, camera.y - (camera.y - proof.High().y - 0.02f) / ratio);
        }
    }

    /// 列の箱 1 つを書き込む。箱の下側を切ったあと、カメラ側を向く面だけを書く。
    void Draw(TerrainVolume box) const
    {
        if (!inside) {
            ClipBoxBelowHorizon(box);
        }
        if (box.low.y > box.high.y) {
            return;
        }
        const auto& a = box.low;
        const auto& b = box.high;
        // 6 面 (-Z, +Z, -X, +X, -Y, +Y) のうち、眼点が面の外側にあるものだけを書く対象にする。
        const std::array<bool, 6> visible{{!selectFaces || eyeLow[2] <= a.z, !selectFaces || eyeHigh[2] >= b.z,
            !selectFaces || eyeLow[0] <= a.x, !selectFaces || eyeHigh[0] >= b.x,
            !selectFaces || eyeLow[1] <= a.y, !selectFaces || eyeHigh[1] >= b.y}};
        uint8_t faceMask = 0;
        for (size_t index = 0; index < visible.size(); ++index) {
            if (visible[index]) {
                faceMask |= uint8_t(1u << index);
            }
        }
        visibility.occlusion.occlusionCuller->RasterBox(box.low, box.high, faceMask);
    }

    /// 遠くて起伏の小さい節を、列を 1 つずつ書かずに、最も低い上面までの 1 つの箱として書く。書いたら true。
    /// 距離が節の幅の 3 倍より遠く、高さの差が距離の 0.5% 以下のときだけ使い、大きな谷を塞ぐことは避ける。外接箱の最も高い面で谷を塞がない。
    bool TryDrawFarFlatNode(const TerrainVolumeNode& node) const
    {
        const auto& box = node.bounds;
        if (!node.fillsFootprint || node.lowestRoof <= box.low.y) {
            return false;
        }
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
            Draw(interior);
            return true;
        }
        return false;
    }

    /// 節の中心からカメラまでの距離の 2 乗を返す。近い子から先に調べるための並べ替えに使う。
    float CenterDistanceSq(uint32_t child) const
    {
        const auto& b = proof.Nodes()[child].bounds;
        return ((b.low + b.high) * 0.5f - camera).LengthSq();
    }

    /// 列の木の節を、再帰で調べる。視錐台の外の節と、すでに隠れている節は飛ばし、カメラに近い子から先に調べる。
    void Visit(uint32_t index) const
    {
        const auto& node = proof.Nodes()[index];
        const auto& box = node.bounds;
        // どの列も地形の最小の高さを共有する。下面が上面より上になった (箱が裏返った) 節には、描ける列が無い。
        if (box.low.y > box.high.y) {
            return;
        }
        const auto& cullingFrustum = visibility.culling.cullingView.frustum;
        if (visibility.culling.frustumCullingEnabled && cullingFrustum
            && !cullingFrustum->IntersectsAABB((box.low + box.high) * 0.5f, (box.high - box.low) * 0.5f)) {
            return;
        }
        if (!visibility.occlusion.occlusionCuller->TestAabb(box.low, box.high)) {
            return;
        }
        if (TryDrawFarFlatNode(node)) {
            return;
        }
        // 葉 (列を直接持つ節) なら、列の箱を 1 つずつ書く。内部の節なら、子を調べる。
        if (node.count) {
            for (uint32_t i = node.first; i < node.first + node.count; ++i) {
                Draw(proof.Volumes()[i].bounds);
            }
            return;
        }
        const bool leftFirst = CenterDistanceSq(node.left) < CenterDistanceSq(node.right);
        Visit(leftFirst ? node.left : node.right);
        Visit(leftFirst ? node.right : node.left);
    }
};
} // namespace

/// @note 連続した高さ場の上から列 (高さの柱) の中へ入る視線は、列より手前で必ず実際の地表を横切る。穴・段差・近クリップ面との交差は、この性質が成り立たないので、証明の対象にしない。
/// @see https://www.pbr-book.org/4ed/Shapes/Basic_Shape_Interface Conservative bounds must enclose the represented surface.
bool RasterTerrainHeightField(const ViewVisibility& visibility)
{
    // 平行投影 (正射影) では視線が平行で、1 点から広がらないので、ここで使う証明が成り立たない。使わず偽を返す。
    // TerrainHeightFieldProof が作る「列の木構造」を、カメラに近い側から順に調べ、見えている列だけを箱として書く。三角形を 1 つずつ書くより少ない処理で済む。
    // 正投影の平行レイは camera を共通始点とする領域進入の証明を満たさない。
    if (IsOrthographicProjection(visibility.core.GetCamera().m_projection)) {
        return false;
    }
    // 列の木構造 (地形の証明) を作る。スレッドごとの変数に持って、毎フレームのメモリ確保を減らす。作れなければ偽を返す。
    // thread_local でも他スレッドからの無効化漏れは起きない。Build が毎回入力の鍵 (地形の形状・世代) を比べ、違えば作り直すため、無効化の通知を必要としない。
    thread_local TerrainHeightFieldProof proof;
    if (!proof.Build(visibility)) {
        return false;
    }
    const auto projection = MakeJitteredProjection(visibility.core.GetCamera(), visibility.core.Layout().taaJitterNdcX, visibility.core.Layout().taaJitterNdcY);
    const auto view = visibility.core.GetCamera().GetViewMatrix();
    const auto inverseView = math::Matrix4::Inverse(view);
    NearFootprint footprint;
    if (!ComputeNearFootprint(visibility, projection, inverseView, footprint)) {
        return true;
    }
    const auto camera = visibility.core.GetCamera().m_position;
    // カメラが、地形全体の XZ の範囲の中にあるかを調べる。外にあるなら、カメラが地形より高い位置にある場合だけ書き込む。中にあるなら、近クリップ面が地形より上にあることを確かめてから書く。
    const bool inside = camera.x >= proof.Low().x && camera.x <= proof.High().x && camera.z >= proof.Low().z && camera.z <= proof.High().z;
    if ((!inside && (footprint.low.y <= proof.High().y + 0.01f || camera.y <= proof.High().y + 0.01f))
        || (inside && !NearPlaneAboveTerrainHeightField(visibility, proof, footprint))) {
        return true;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainRaster");
    // 箱のうち、カメラ側を向く面 (カメラが面の外側にある面) だけを書く。判定が不確実な箱は、両方の面を残す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_rasterizer_desc FrontCounterClockwise and back-face culling.
    TerrainBoxRasterizer rasterizer{visibility, proof, camera, inside, CanSelectFaces(visibility, projection, view, inverseView)};
    if (rasterizer.selectFaces) {
        rasterizer.selectFaces = ComputeEyeRange(camera, proof.Nodes()[0].bounds, inverseView, rasterizer.eyeLow, rasterizer.eyeHigh);
    }
    rasterizer.Visit(0);
    return true;
}

} // namespace fbzz::renderer
