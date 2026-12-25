/// @file    FiberGeometry.cpp
/// @brief   継ぎ目を共有した辺ごとに根元固定の分割 Fin を生成する。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace fbzz::renderer {
namespace {
// メッシュの辺 1 本の情報。輪郭 (シルエット) の判定に、辺を共有する 2 面の法線を使う。
struct FiberEdge {
    uint32_t m_first = 0;  ///< 辺の 1 つ目の頂点番号。
    uint32_t m_second = 0;  ///< 辺の 2 つ目の頂点番号。
    math::Vector3 m_normals[2];  ///< 辺を共有する 2 面の法線。
    uint32_t m_faces = 0;  ///< 辺を共有する面の数。
};

/// 生成量の上限。巨大メッシュへの誤設定で Editor がメモリを使い切らないよう拒否する。
constexpr size_t MAX_INPUT_INDICES = 600000;
/// 板 1 枚を縦に FIN_SEGMENTS (4) 分割して、根元から先端へ向けて曲げやすくする。
constexpr uint32_t FIN_SEGMENTS = 4;

/// 三角形の辺 1 本の使用記録。溶接後の頂点番号の組をキーにして、同じ辺を共有する面を集める。
struct EdgeUse {
    std::pair<uint32_t, uint32_t> m_key;  ///< 辺の頂点の組をキーにした識別子。
    uint32_t m_first = 0;  ///< 辺の 1 つ目の頂点番号。
    uint32_t m_second = 0;  ///< 辺の 2 つ目の頂点番号。
    math::Vector3 m_normal;  ///< 辺の法線。
};

/// @brief スキニングメッシュの位置・法線・UV だけを写した通常のメッシュを作る。
Mesh MakeSurfaceMesh(const Mesh& mesh)
{
    std::vector<Vertex> vertices;
    for (const auto& v : mesh.cpuSkinnedVertices) {
        Vertex vertex;
        vertex.position = v.position;
        vertex.normal = v.normal;
        vertex.uv = v.uv;
        vertices.push_back(vertex);
    }
    Mesh surface;
    surface.cpuVertices = std::move(vertices);
    surface.cpuIndices = mesh.cpuIndices;
    return surface;
}

/// @brief スキニングメッシュの板を作る。通常の頂点へ移して同じ処理で作り、あとで骨の番号と重みを元の頂点から写す。
bool BuildSkinnedFins(const Mesh& mesh, FiberFinMesh& out)
{
    if (mesh.cpuSkinnedVertices.empty()) {
        return false;
    }
    FiberFinMesh result;
    if (!BuildFiberFins(MakeSurfaceMesh(mesh), result)) {
        return false;
    }
    for (size_t i = 0; i < result.m_vertices.size(); ++i) {
        const auto& source = mesh.cpuSkinnedVertices[result.m_sourceVertices[i]];
        std::copy_n(source.boneIndices, 4, result.m_vertices[i].m_boneIndices);
        std::copy_n(source.boneWeights, 4, result.m_vertices[i].m_boneWeights);
    }
    out = std::move(result);
    return true;
}

/// @brief 位置・法線・UV に NaN や無限大が含まれていないか。含まれると以降の計算が壊れる。
bool HasOnlyFiniteVertices(const Mesh& mesh)
{
    for (const auto& vertex : mesh.cpuVertices) {
        if (!math::IsFinite(vertex.position) || !math::IsFinite(vertex.normal)
            || !std::isfinite(vertex.uv.x) || !std::isfinite(vertex.uv.y)) {
            return false;
        }
    }
    return true;
}

/// @brief 位置が同じ頂点群 (溶接) に番号を付ける。UV や法線の継ぎ目で頂点が分かれていても、同じ辺として扱うため。
/// @note 溶接番号は同じ位置の頂点群が最初に現れた順。木構造の map を使わず整列した配列で一括に求める。
std::vector<uint32_t> WeldVertexIds(const Mesh& mesh)
{
    const auto positionKey = [&mesh](uint32_t vertex) {
        const auto& p = mesh.cpuVertices[vertex].position;
        return std::array{ p.x, p.y, p.z };
    };
    std::vector<uint32_t> byPosition(mesh.cpuVertices.size());
    for (uint32_t i = 0; i < byPosition.size(); ++i) {
        byPosition[i] = i;
    }
    std::sort(byPosition.begin(), byPosition.end(), [&](uint32_t a, uint32_t b) {
        const auto ka = positionKey(a), kb = positionKey(b);
        return ka < kb || (!(kb < ka) && a < b);
    });
    std::vector<uint32_t> groupOf(mesh.cpuVertices.size());
    std::vector<uint32_t> groupFirst;
    for (size_t i = 0; i < byPosition.size(); ++i) {
        if (i == 0 || positionKey(byPosition[i - 1]) < positionKey(byPosition[i])) {
            groupFirst.push_back(byPosition[i]);
        }
        groupOf[byPosition[i]] = static_cast<uint32_t>(groupFirst.size() - 1);
    }
    std::vector<uint32_t> groupOrder(groupFirst.size());
    for (uint32_t i = 0; i < groupOrder.size(); ++i) {
        groupOrder[i] = i;
    }
    std::sort(groupOrder.begin(), groupOrder.end(), [&](uint32_t a, uint32_t b) { return groupFirst[a] < groupFirst[b]; });
    std::vector<uint32_t> groupId(groupFirst.size());
    for (uint32_t id = 0; id < groupOrder.size(); ++id) {
        groupId[groupOrder[id]] = id;
    }
    std::vector<uint32_t> vertexIds(mesh.cpuVertices.size());
    for (size_t i = 0; i < vertexIds.size(); ++i) {
        vertexIds[i] = groupId[groupOf[i]];
    }
    return vertexIds;
}

/// @brief 三角形ごとに法線を求め、3 本の辺の使用記録を集める。範囲外のインデックスや非有限の法線は false。
/// @note 面積がほぼ 0 の三角形 (潰れている) は法線が定まらないので飛ばす。
bool CollectEdgeUses(const Mesh& mesh, const std::vector<uint32_t>& vertexIds, std::vector<EdgeUse>& uses)
{
    uses.reserve(mesh.cpuIndices.size());
    for (size_t i = 0; i < mesh.cpuIndices.size(); i += 3) {
        const uint32_t indices[] = { mesh.cpuIndices[i], mesh.cpuIndices[i + 1], mesh.cpuIndices[i + 2] };
        for (auto index : indices) {
            if (index >= mesh.cpuVertices.size()) {
                return false;
            }
        }
        const auto& a = mesh.cpuVertices[indices[0]].position;
        const auto& b = mesh.cpuVertices[indices[1]].position;
        const auto& c = mesh.cpuVertices[indices[2]].position;
        const auto normal = math::Vector3::Cross(b - a, c - a);
        if (!math::IsFinite(normal)) {
            return false;
        }
        if (normal.LengthSq() <= 1.0e-16f) {
            continue;
        }
        const auto unitNormal = normal.Normalized();
        for (uint32_t e = 0; e < 3; ++e) {
            const uint32_t first = indices[e], second = indices[(e + 1) % 3];
            uses.push_back({ std::minmax(vertexIds[first], vertexIds[second]), first, second, unitNormal });
        }
    }
    return true;
}

/// @brief 同じ辺を共有する面を束ね、1 辺 1 件にする。3 面以上が共有する辺 (非多様体) は形が定まらないので false。
/// @note 安定整列で面の出現順を保ち、1 本目の面の頂点と法線を辺の代表にする。
bool MergeEdgeUses(std::vector<EdgeUse>& uses, std::vector<FiberEdge>& edges)
{
    std::stable_sort(uses.begin(), uses.end(), [](const EdgeUse& a, const EdgeUse& b) { return a.m_key < b.m_key; });
    for (size_t i = 0; i < uses.size();) {
        size_t end = i + 1;
        while (end < uses.size() && uses[end].m_key == uses[i].m_key) {
            ++end;
        }
        if (end - i > 2) {
            return false;
        }
        FiberEdge edge;
        edge.m_first = uses[i].m_first;
        edge.m_second = uses[i].m_second;
        edge.m_normals[0] = uses[i].m_normal;
        edge.m_normals[1] = uses[end - 1].m_normal;
        edge.m_faces = static_cast<uint32_t>(end - i);
        edges.push_back(edge);
        i = end;
    }
    return true;
}

/// @brief 辺 1 本ぶんの板を末尾へ追加する。2 端点 x (分割数 + 1) 段の頂点を作り、各段の間を三角形 2 枚 (6 インデックス) でつなぐ。
bool AppendFinStrip(const Mesh& mesh, const FiberEdge& edge, FiberFinMesh& result)
{
    const Vertex* vertices[] = { &mesh.cpuVertices[edge.m_first], &mesh.cpuVertices[edge.m_second] };
    // 辺の UV 上の長さを求める。UV が潰れている辺では、代わりに 3D の辺の長さを使い、板に付けるテクスチャの幅を保つ。
    const auto uvDelta = vertices[1]->uv - vertices[0]->uv;
    const float uvLength = std::sqrt(uvDelta.x * uvDelta.x + uvDelta.y * uvDelta.y);
    const float edgeLength = (vertices[1]->position - vertices[0]->position).Length();
    if (!std::isfinite(uvLength) || !std::isfinite(edgeLength)) {
        return false;
    }
    const auto base = static_cast<uint32_t>(result.m_vertices.size());
    // h は根元 (0) から先端 (1) までの高さ方向の位置。各段に両端点の頂点を 1 つずつ置く。
    for (uint32_t h = 0; h <= FIN_SEGMENTS; ++h) {
        for (uint32_t side = 0; side < 2; ++side) {
            const auto& source = *vertices[side];
            const auto normal = source.normal.LengthSq() > 1.0e-12f
                ? source.normal.Normalized() : edge.m_normals[0];
            result.m_vertices.push_back({ source.position, normal, source.uv,
                edge.m_normals[0], edge.m_normals[1], static_cast<float>(h) / FIN_SEGMENTS,
                side == 0 ? 0.0f : (uvLength > 1.0e-6f ? uvLength : edgeLength),
                side == 0 ? math::Vector3{} : vertices[1]->position - vertices[0]->position });
            result.m_sourceVertices.push_back(side == 0 ? edge.m_first : edge.m_second);
        }
    }
    for (uint32_t h = 0; h < FIN_SEGMENTS; ++h) {
        const uint32_t p = base + h * 2;
        result.m_indices.insert(result.m_indices.end(), { p, p + 1, p + 2, p + 2, p + 1, p + 3 });
    }
    return true;
}

} // namespace

// メッシュの辺に沿って、細い板 (フィン: 毛の輪郭を描くための帯状の面) を作る。成功すれば out に入れて true。
// 見る角度で輪郭になる辺に毛の厚みを出すための下準備。入力が不正 (非有限の値・範囲外のインデックス・3 面以上が共有する辺) なら false。
bool BuildFiberFins(const Mesh& mesh, FiberFinMesh& out)
{
    if (mesh.isSkinned) {
        return BuildSkinnedFins(mesh, out);
    }
    if (mesh.cpuIndices.size() % 3 != 0 || mesh.cpuIndices.size() > MAX_INPUT_INDICES || !HasOnlyFiniteVertices(mesh)) {
        return false;
    }
    std::vector<EdgeUse> uses;
    if (!CollectEdgeUses(mesh, WeldVertexIds(mesh), uses)) {
        return false;
    }
    std::vector<FiberEdge> edges;
    if (!MergeEdgeUses(uses, edges)) {
        return false;
    }
    FiberFinMesh result;
    result.m_vertices.reserve(edges.size() * (FIN_SEGMENTS + 1) * 2);
    result.m_indices.reserve(edges.size() * FIN_SEGMENTS * 6);
    for (const auto& edge : edges) {
        if (!AppendFinStrip(mesh, edge, result)) {
            return false;
        }
    }
    out = std::move(result);
    return true;
}

// 距離に応じて、毛の層 (シェル: 面を少しずつ膨らませて重ねる描き方) の枚数を決める。
// 近い (nearDistance 以下) ほど maximum、遠い (farDistance 以上) ほど minimum とし、間は 3 段階 (最大・中間・最小) に切り替える。
int FiberLodShellCount(int maximum, int minimum, float distance, float nearDistance, float farDistance)
{
    maximum = std::clamp(maximum, 1, 64);
    minimum = std::clamp(minimum, 1, maximum);
    if (!std::isfinite(distance) || !std::isfinite(nearDistance) || !std::isfinite(farDistance)) {
        return maximum;
    }
    // 距離を 0 (近い) 〜 1 (遠い) に正規化する。分母は 0 割りを避けるため下限を付ける。
    const float t = std::clamp((distance - nearDistance) / std::max(farDistance - nearDistance, 0.01f), 0.0f, 1.0f);
    const int level = t < 0.33f ? maximum : t < 0.66f ? (maximum + minimum) / 2 : minimum;
    return std::max(level, 1);
}

namespace {
/// @brief 簡単な乱数生成 (線形合同法)。同じ seed なら毎回同じ毛が生えるので、再現性がある。
struct BladeRandom {
    uint32_t m_seed = 0;  ///< 乱数の状態。
    /// @brief 上位 24 ビットを使って 0〜1 未満の値を返す。
    float Next()
    {
        m_seed = m_seed * 1664525u + 1013904223u;
        return static_cast<float>(m_seed >> 8) / 16777216.0f;
    }
};

/// @brief 根元を散らす対象のメッシュと、その面積の累積和・幅・頂点 α 利用の指定。
struct BladeScatter {
    const Mesh& m_mesh;  ///< 根元を散らすメッシュ。
    const std::vector<float>& m_areas;  ///< 三角形の面積の累積和。
    float m_total;  ///< 全三角形の面積の合計。
    float m_width;  ///< 1 本の幅。
    bool m_densityFromVertexAlpha;  ///< 頂点色の A を採択確率に使うか。
};

/// @brief 三角形の面積を累積して並べる (累積和)。入力が不正 (範囲外のインデックス・非有限の値) なら false。
/// @note 乱数で選んだ値が、どの三角形の区間に入るかで、面積に比例した確率で三角形を選べる。
bool AccumulateTriangleAreas(const Mesh& mesh, std::vector<float>& areas, float& total)
{
    for (size_t i = 0; i < mesh.cpuIndices.size(); i += 3) {
        for (size_t j = 0; j < 3; ++j) {
            if (mesh.cpuIndices[i+j] >= mesh.cpuVertices.size()) {
                return false;
            }
        }
        const auto& a = mesh.cpuVertices[mesh.cpuIndices[i]];
        const auto& b = mesh.cpuVertices[mesh.cpuIndices[i+1]];
        const auto& c = mesh.cpuVertices[mesh.cpuIndices[i+2]];
        if (!math::IsFinite(a.position) || !math::IsFinite(b.position) || !math::IsFinite(c.position)
            || !math::IsFinite(a.normal) || !math::IsFinite(b.normal) || !math::IsFinite(c.normal)) {
            return false;
        }
        total += math::Vector3::Cross(b.position-a.position, c.position-a.position).Length() * 0.5f;
        areas.push_back(total);
    }
    return true;
}

/// @brief 三角形の 3 頂点と重心座標 (3 頂点への重み) から、毛 1 本の根元を作る。
/// @note 位置・法線・UV を重みで補間し、毛の向き (接線・従接線) を法線から作る。補助軸は、法線が真上に近いとき X 軸に切り替えて外積が潰れないようにする。
FiberBladeRoot MakeBladeRoot(const std::array<const Vertex*, 3>& corners, const std::array<float, 3>& weights,
                             float width, BladeRandom& random)
{
    const auto& a = *corners[0];
    const auto& b = *corners[1];
    const auto& c = *corners[2];
    const float wa = weights[0], wb = weights[1], wc = weights[2];
    const auto root = a.position*wa + b.position*wb + c.position*wc;
    auto normal = a.normal*wa + b.normal*wb + c.normal*wc;
    normal = normal.LengthSq() > 1.0e-12f ? normal.Normalized() : math::Vector3{0,1,0};
    const auto uv = a.uv*wa + b.uv*wb + c.uv*wc;
    const float angle = random.Next()*6.2831853f;
    const auto axis = std::abs(normal.y) < 0.9f ? math::Vector3{0,1,0} : math::Vector3{1,0,0};
    const auto tangent = math::Vector3::Cross(normal,axis).Normalized();
    const auto bitangent = math::Vector3::Cross(normal,tangent);
    FiberBladeRoot bladeRoot;
    bladeRoot.m_position = root;
    bladeRoot.m_normal = normal;
    bladeRoot.m_u = uv.x;
    bladeRoot.m_v = uv.y;
    bladeRoot.m_height = 0.65f + random.Next()*0.35f;
    bladeRoot.m_rank = random.Next();
    // 2 枚目のリボンは 90 度回した十字。回転後の幅ベクトルを CPU で確定し、GPU で三角関数を再評価しない。
    for (uint32_t ribbon=0; ribbon<2; ++ribbon) {
        const float turn = angle + static_cast<float>(ribbon)*1.5707963f;
        (ribbon == 0 ? bladeRoot.m_side0 : bladeRoot.m_side1)
            = (tangent*std::cos(turn)+bitangent*std::sin(turn))*width*0.5f;
    }
    return bladeRoot;
}

/// @brief 毛 1 本ぶんの乱数を引いて根元を作る。間引かれた (採択されなかった) ときは false。
bool TryMakeBlade(const BladeScatter& scatter, BladeRandom& random, FiberBladeRoot& out)
{
    // 面積に比例した確率で三角形を選ぶ。累積面積の中で target を超える最初の位置が、選ばれた三角形。
    const float target = random.Next() * scatter.m_total;
    const auto& areas = scatter.m_areas;
    const size_t triangle = static_cast<size_t>(std::upper_bound(areas.begin(), areas.end(), target) - areas.begin());
    if (triangle >= areas.size()) {
        return false;
    }
    const auto& mesh = scatter.m_mesh;
    const std::array<const Vertex*, 3> corners = {
        &mesh.cpuVertices[mesh.cpuIndices[triangle*3]],
        &mesh.cpuVertices[mesh.cpuIndices[triangle*3+1]],
        &mesh.cpuVertices[mesh.cpuIndices[triangle*3+2]] };
    // 三角形の中の位置を、重心座標 (3 頂点への重み) で一様にばらまく。u の平方根を使うのは、そのままだと頂点付近に偏るのを補正するため。
    const float u = std::sqrt(random.Next()), v = random.Next();
    const std::array<float, 3> weights = { 1-u, u*(1-v), u*v };
    if (scatter.m_densityFromVertexAlpha) {
        // 頂点カラーの A がほぼ 1 なら乱数を引かない。全面 1 のメッシュでは、フラグ無効のときと同じ根元になる (乱数列がずれないため)。
        const float alpha = corners[0]->color.w*weights[0] + corners[1]->color.w*weights[1] + corners[2]->color.w*weights[2];
        if (alpha < 0.999f && random.Next() >= alpha) {
            return false;
        }
    }
    out = MakeBladeRoot(corners, weights, scatter.m_width, random);
    return true;
}
} // namespace

// メッシュ表面に、草のような毛 (ブレード) の根元を乱数で散らす。density は 1 面積あたりの本数、width は 1 本の幅。
// 面積に比例して三角形を選び、その中の位置を一様に選ぶので、大きな面ほど多く、場所による偏りがない。
bool BuildFiberBlades(const Mesh& mesh, float density, float width, uint32_t seed, std::vector<FiberBladeRoot>& out,
                      bool densityFromVertexAlpha)
{
    if (mesh.isSkinned || mesh.cpuIndices.size() % 3 != 0 || mesh.cpuIndices.size() > MAX_INPUT_INDICES
        || !std::isfinite(density) || density <= 0 || !std::isfinite(width) || width <= 0) {
        return false;
    }
    std::vector<float> areas;
    float total = 0;
    if (!AccumulateTriangleAreas(mesh, areas, total)) {
        return false;
    }
    if (!std::isfinite(total) || total * density > static_cast<float>(FIBER_MAX_BLADES)) {
        return false;
    }
    std::vector<FiberBladeRoot> result;
    const auto count = static_cast<uint32_t>(total * density);
    result.reserve(count);
    const BladeScatter scatter{ mesh, areas, total, width, densityFromVertexAlpha };
    BladeRandom random{ seed };
    for (uint32_t blade = 0; blade < count; ++blade) {
        FiberBladeRoot bladeRoot;
        if (TryMakeBlade(scatter, random, bladeRoot)) {
            result.push_back(bladeRoot);
        }
    }
    out=std::move(result);
    return true;
}
} // namespace fbzz::renderer
