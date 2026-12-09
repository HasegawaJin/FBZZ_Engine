/// @file    StaticClusterLod.cpp
/// @brief   静的な形状のクラスター LOD を作る。空間で区画に分け、区画の境界を保ったまま辺を縮めて三角形を減らす。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#include "StaticClusterLod.hpp"
#include <Graphics/RHI/Geometry/WaterSurfaceCluster.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>

namespace fbzz::renderer {
namespace {

using math::Vector3;
using ClusterTriangle = std::array<uint32_t, 3>;
using ClusterEdge = std::pair<uint32_t, uint32_t>;
// クラスター (三角形を小さな塊に分けたもの。遠くでは塊ごと粗い版に差し替える) の各種の上限。
// 葉 (最も細かい塊) は 192 三角形、2 つを合わせた親は 768 三角形まで、元メッシュは 100 万三角形まで、簡略化は 8 ラウンドまで。
constexpr size_t STATIC_CLUSTER_LEAF_TRIANGLES = 192;
constexpr size_t STATIC_CLUSTER_MAX_PARENT_TRIANGLES = 768;
constexpr size_t STATIC_CLUSTER_MAX_SOURCE_TRIANGLES = 1000000;
constexpr size_t STATIC_CLUSTER_MAX_ROUNDS = 8;

// 辺ごとの使われ方。ちょうど 2 枚の三角形が逆向きに共有していれば、閉じた面の内部の辺。
struct ClusterEdgeUse {
    unsigned count = 0;  ///< 辺を使う三角形の数。
    int orientation = 0;  ///< 辺の向きの累計。
};

// 頂点ごとの使われ方。隣の頂点・使う面・動かせない (locked) か・同じラウンドで予約済みか。
struct ClusterVertexUse {
    std::vector<uint32_t> neighbors;  ///< 隣接する頂点。
    std::vector<size_t> faces;  ///< 頂点を使う面。
    bool locked = false;  ///< ロックされた (簡略化で動かせない) 頂点か。
    bool reserved = false;  ///< 予約済みの頂点か。
};

// 潰す候補の辺。短い辺ほど潰しても形が変わりにくいので、長さの 2 乗の小さい順に試す。
struct ClusterEdgeCandidate {
    uint32_t first;  ///< 辺の 1 つ目の頂点番号。
    uint32_t second;  ///< 辺の 2 つ目の頂点番号。
    float lengthSquared;  ///< 辺の長さの 2 乗。
};

// 三角形が潰れている (同じ頂点を 2 回使っている) かを返す。
[[nodiscard]] bool ClusterDegenerate(const ClusterTriangle& tri)
{
    return tri[0] == tri[1] || tri[1] == tri[2] || tri[2] == tri[0];
}

// 三角形の法線 (長さは面積の 2 倍に比例)。向きの反転や潰れの検査に使う。
[[nodiscard]] Vector3 ClusterNormal(const ClusterTriangle& tri, std::span<const Vector3> positions)
{
    return Vector3::Cross(positions[tri[1]] - positions[tri[0]], positions[tri[2]] - positions[tri[0]]);
}

/// @note 内部の頂点は、周囲の三角形が 1 周する輪 (円盤状) をなしている必要がある。辺の使用回数だけでは、2 つの扇が 1 点でつながる「蝶ネクタイ」形も通ってしまう。
// 頂点の周りの三角形が、1 周する輪になっているか調べる。面を隣から隣へたどって、元の隣に戻り、かつ全部の面を 1 回ずつ通れば true。
[[nodiscard]] bool HasClusterDisk(uint32_t vertex, const ClusterVertexUse& use,
    std::span<const ClusterTriangle> triangles)
{
    if (use.faces.size() != use.neighbors.size() || use.faces.size() < 3) {
        return false;
    }
    uint32_t next = use.neighbors.front();
    for (size_t step = 0; step < use.faces.size(); ++step) {
        const auto face = std::find_if(use.faces.begin(), use.faces.end(), [&](size_t index) {
            const auto& tri = triangles[index];
            const size_t corner = std::find(tri.begin(), tri.end(), vertex) - tri.begin();
            return tri[(corner + 1) % 3] == next;
        });
        if (face == use.faces.end()) {
            return false;
        }
        const auto& tri = triangles[*face];
        const size_t corner = std::find(tri.begin(), tri.end(), vertex) - tri.begin();
        next = tri[(corner + 2) % 3];
        if (next == use.neighbors.front()) {
            return step + 1 == use.faces.size();
        }
    }
    return false;
}

/// @note 両端点の共通の隣接頂点は、ちょうど 2 つ (潰す辺を挟む 2 枚の三角形の対角) でなければならない。それ以外だと、潰したときに面が貼り合わさってしまう。
// 辺 (from → to) を潰して from を to に統合しても、形が壊れないかを調べる。
// 共通の隣接が 2 つであること、同じ三角形が重複しないこと、三角形の向きが大きく変わらないこと (法線の内積が基準以上)、を確かめる。
// 水面などで preserveXZ のときは、上下の向き (法線の Y の符号) が反転しないことも要る。
[[nodiscard]] bool CanCollapseClusterEdge(uint32_t from, uint32_t to,
    std::span<const ClusterVertexUse> uses, std::span<const ClusterTriangle> triangles,
    std::span<const Vector3> positions, bool preserveXZ)
{
    size_t common = 0;
    for (uint32_t neighbor : uses[from].neighbors) {
        common += std::binary_search(uses[to].neighbors.begin(), uses[to].neighbors.end(), neighbor);
    }
    if (common != 2) {
        return false;
    }

    for (size_t face : uses[from].faces) {
        const ClusterTriangle& source = triangles[face];
        if (std::find(source.begin(), source.end(), to) != source.end()) {
            continue;
        }
        ClusterTriangle replacement = source;
        *std::find(replacement.begin(), replacement.end(), from) = to;
        auto replacementKey = replacement;
        std::sort(replacementKey.begin(), replacementKey.end());
        for (size_t neighborFace : uses[to].faces) {
            auto key = triangles[neighborFace];
            std::sort(key.begin(), key.end());
            if (key == replacementKey) {
                return false;
            }
        }
        const Vector3 before = ClusterNormal(source, positions);
        const Vector3 after = ClusterNormal(replacement, positions);
        if (preserveXZ && !((before.y > 0.0f && after.y > 0.0f)
            || (before.y < 0.0f && after.y < 0.0f))) {
            return false;
        }
        const double lengthProduct = static_cast<double>(before.LengthSq()) * after.LengthSq();
        if (!std::isfinite(lengthProduct) || lengthProduct <= 0.0
            || Vector3::Dot(before, after) <= 0.25 * std::sqrt(lengthProduct)) {
            return false;
        }
    }
    return true;
}

/// 1 ラウンドで共通に使う入力。潰す対象の三角形・頂点位置・目標の三角形数・水面向けの向き保持・スキニングの骨グループ。
struct ClusterRound {
    const std::vector<ClusterTriangle>& triangles;  ///< 潰す対象の三角形。
    std::span<const Vector3> positions;  ///< 頂点の位置。
    size_t target;  ///< 目標の三角形数。
    bool preserveXZ;  ///< 水平面を保つ (法線の Y の符号を反転させない) か。
    std::span<const uint32_t> skinGroups;  ///< スキニングの骨グループ。空なら骨を考えない。
};

/// 頂点と辺の使われ方、および潰す候補の辺。
struct ClusterTopology {
    std::vector<ClusterVertexUse> uses;  ///< 頂点ごとの使われ方。
    std::vector<ClusterEdgeCandidate> candidates;  ///< 潰す候補の辺 (短い順)。
};

/// 全三角形を走査して、頂点と辺の使われ方を集め、動かせない頂点に印を付け、潰す候補の辺を短い順に並べる。
[[nodiscard]] ClusterTopology BuildClusterTopology(const ClusterRound& round, std::span<const uint8_t> protectedVertices)
{
    const auto& triangles = round.triangles;
    const auto positions = round.positions;
    ClusterTopology topology;
    auto& uses = topology.uses;
    uses.resize(positions.size());
    // 潰れた三角形に使われる頂点は動かせない。
    std::map<ClusterEdge, ClusterEdgeUse> edges;
    for (size_t face = 0; face < triangles.size(); ++face) {
        const auto& tri = triangles[face];
        const bool degenerate = ClusterDegenerate(tri) || !(ClusterNormal(tri, positions).LengthSq() > 0.0f);
        for (size_t corner = 0; corner < 3; ++corner) {
            const uint32_t a = tri[corner], b = tri[(corner + 1) % 3];
            uses[a].faces.push_back(face);
            uses[a].locked |= degenerate;
            auto& edge = edges[std::minmax(a, b)];
            ++edge.count;
            edge.orientation += a < b ? 1 : -1;
        }
    }
    // 辺ごとに隣接を記録する。ちょうど 2 面で向きが揃った辺だけを、潰す候補にする。
    auto& candidates = topology.candidates;
    for (const auto& [endpoints, edge] : edges) {
        const auto [a, b] = endpoints;
        uses[a].neighbors.push_back(b);
        uses[b].neighbors.push_back(a);
        if (edge.count != 2 || edge.orientation != 0) {
            uses[a].locked = uses[b].locked = true;
        } else {
            const float length = (positions[a] - positions[b]).LengthSq();
            if (std::isfinite(length) && length > 0.0f) {
                candidates.push_back({a, b, length});
            }
        }
    }
    // 保護された頂点 (継ぎ目)、または周囲が輪になっていない頂点 (縁や蝶ネクタイ) は動かさない。
    for (uint32_t i = 0; i < uses.size(); ++i) {
        auto& use = uses[i];
        std::sort(use.neighbors.begin(), use.neighbors.end());
        use.locked |= protectedVertices[i] || !HasClusterDisk(i, use, triangles);
    }
    // 短い辺から順に試す。長さが同じなら頂点番号で順序を決め、結果が毎回同じになるようにする。
    std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        return std::tie(a.lengthSquared, a.first, a.second) < std::tie(b.lengthSquared, b.first, b.second);
    });
    return topology;
}

/// 潰した辺とその周囲の頂点を「予約」して、同じラウンドで隣り合う辺を潰さない。
/// 互いに重ならない範囲だけを潰すので、ラウンド開始時の形に対する検査が、すべての採用した縮退で有効なままになる。
void ReserveClusterNeighborhood(std::vector<ClusterVertexUse>& uses, uint32_t a, uint32_t b)
{
    uses[a].reserved = uses[b].reserved = true;
    for (uint32_t neighbor : uses[a].neighbors) {
        uses[neighbor].reserved = true;
    }
    for (uint32_t neighbor : uses[b].neighbors) {
        uses[neighbor].reserved = true;
    }
}

/// 短い辺から順に、潰せるものを潰して remap に記録する。三角形の数が target 以下になれば止める。最大の移動距離を返す。
[[nodiscard]] float CollapseShortestEdges(const ClusterRound& round, ClusterTopology& topology, std::vector<uint32_t>& remap)
{
    auto& uses = topology.uses;
    size_t remaining = round.triangles.size();
    float maxMovement = 0.0f;
    for (const auto& edge : topology.candidates) {
        if (remaining <= round.target) {
            break;
        }
        const auto a = edge.first, b = edge.second;
        if (uses[a].locked || uses[b].locked || uses[a].reserved || uses[b].reserved) {
            continue;
        }
        // スキニングのメッシュでは、骨の影響が違う頂点同士は統合しない (動きが変わってしまうため)。
        if (!round.skinGroups.empty() && round.skinGroups[a] != round.skinGroups[b]) {
            continue;
        }
        if (CanCollapseClusterEdge(a, b, uses, round.triangles, round.positions, round.preserveXZ)) {
            remap[a] = b;
        }
        else if (CanCollapseClusterEdge(b, a, uses, round.triangles, round.positions, round.preserveXZ)) {
            remap[b] = a;
        }
        else {
            continue;
        }
        remaining -= 2;
        maxMovement = (std::max)(maxMovement, std::sqrt(edge.lengthSquared));
        ReserveClusterNeighborhood(uses, a, b);
    }
    return maxMovement;
}

/// 統合を三角形へ反映する。統合で潰れた三角形は取り除く (もとから潰れていたものは残す)。
void ApplyClusterRemap(std::vector<ClusterTriangle>& triangles, const std::vector<uint32_t>& remap)
{
    size_t write = 0;
    for (auto tri : triangles) {
        const bool originallyDegenerate = ClusterDegenerate(tri);
        for (uint32_t& vertex : tri) {
            vertex = remap[vertex];
        }
        if (originallyDegenerate || !ClusterDegenerate(tri)) {
            triangles[write++] = tri;
        }
    }
    triangles.resize(write);
}

// 辺を潰す 1 ラウンド。短い辺から順に、潰せるものを潰して、三角形の数を target に近づける。最大の移動距離を返し、何も潰せなければ 0。
[[nodiscard]] float CollapseClusterRound(std::vector<ClusterTriangle>& triangles,
    std::span<const Vector3> positions, std::span<const uint8_t> protectedVertices, size_t target,
    bool preserveXZ, std::span<const uint32_t> skinGroups)
{
    const ClusterRound round{ triangles, positions, target, preserveXZ, skinGroups };
    ClusterTopology topology = BuildClusterTopology(round, protectedVertices);
    // remap[v] は「v をどの頂点へ統合したか」。最初は自分自身。
    std::vector<uint32_t> remap(positions.size());
    std::iota(remap.begin(), remap.end(), 0u);
    const float maxMovement = CollapseShortestEdges(round, topology, remap);
    if (maxMovement == 0.0f) {
        return 0.0f;
    }
    ApplyClusterRemap(triangles, remap);
    return maxMovement;
}

/// @note 各ラウンドの最大移動量を足し合わせて、連続した縮退の位置誤差の上限とする。
// クラスターの三角形を、およそ半分に簡略化する。使う頂点だけを抜き出して作業用の番号に振り直し、潰すラウンドを繰り返して、成功したら indices を書き換える。
// 戻り値は位置の誤差の上限。
[[nodiscard]] float SimplifyCluster(std::vector<uint32_t>& indices, std::span<const Vector3> sourcePositions,
    std::span<const uint8_t> seams, bool preserveXZ, std::span<const uint32_t> sourceSkinGroups)
{
    std::vector<uint32_t> ids = indices;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::vector<Vector3> positions;
    std::vector<uint8_t> protectedVertices;
    std::vector<uint32_t> skinGroups;
    for (uint32_t id : ids) {
        positions.push_back(sourcePositions[id]);
        protectedVertices.push_back(seams[id]);
        if (!sourceSkinGroups.empty()) {
            skinGroups.push_back(sourceSkinGroups[id]);
        }
    }
    std::vector<ClusterTriangle> triangles(indices.size() / 3);
    for (size_t i = 0; i < indices.size(); ++i) {
        triangles[i / 3][i % 3] = static_cast<uint32_t>(std::lower_bound(ids.begin(), ids.end(), indices[i]) - ids.begin());
    }
    const size_t target = (std::max)(size_t{1}, triangles.size() / 2);
    float error = 0.0f;
    for (size_t round = 0; round < STATIC_CLUSTER_MAX_ROUNDS && triangles.size() > target; ++round) {
        const float movement = CollapseClusterRound(triangles, positions, protectedVertices, target, preserveXZ, skinGroups);
        if (movement == 0.0f) {
            break;
        }
        error = std::nextafter(error + movement, std::numeric_limits<float>::infinity());
    }
    if (error > 0.0f) {
        indices.clear();
        for (const auto& tri : triangles) {
            for (uint32_t index : tri) {
                indices.push_back(ids[index]);
            }
        }
    }
    return error;
}

// 元の三角形 1 枚の情報。重心は、空間を分割するときの目安に使う。ordinal は元の順序で、結果の並びを安定させるために持つ。
struct ClusterSourceTriangle {
    ClusterTriangle indices;  ///< 三角形の頂点番号。
    std::array<float, 3> center;  ///< 三角形の重心。
    size_t ordinal;  ///< 元の三角形の通し番号。
};

// 木の一部 (枝) の途中結果。この枝のインデックス・境界・まだ親を持たないノードの一覧。
struct ClusterBranch {
    std::vector<uint32_t> indices;  ///< クラスターの index。
    StaticClusterNode bounds;  ///< クラスターの境界情報。
    std::vector<uint32_t> roots;  ///< ルートノードの番号。
};

// 境界の箱 (最小・最大の隅) を、別の箱を含むように広げる。
void ExtendClusterBounds(StaticClusterNode& bounds, const Vector3& lo, const Vector3& hi)
{
    bounds.boundsMin = {(std::min)(bounds.boundsMin.x, lo.x), (std::min)(bounds.boundsMin.y, lo.y),
        (std::min)(bounds.boundsMin.z, lo.z)};
    bounds.boundsMax = {(std::max)(bounds.boundsMax.x, hi.x), (std::max)(bounds.boundsMax.y, hi.y),
        (std::max)(bounds.boundsMax.z, hi.z)};
}

// 枝を 1 つのクラスターとして確定する。ノードを追加し、子だったノードに親を設定して、この枝を新しい根とする。
void EmitCluster(ClusterBranch& branch, StaticClusterBuild& output)
{
    const auto node = static_cast<uint32_t>(output.nodes.size());
    for (uint32_t child : branch.roots) {
        output.nodes[child].parent = node;
    }
    branch.roots.assign(1, node);
    output.nodes.push_back(branch.bounds);
    output.indices.insert(output.indices.end(), branch.indices.begin(), branch.indices.end());
    output.ranges.push_back({output.indices.size(), node});
}

// 三角形の集合から、再帰的にクラスターの木を作る。
// 三角形が葉の上限以下なら、そのまま 1 つの葉にする。多ければ、重心の分布が最も広い軸で半分に分け、それぞれを作ってから合わせて簡略化し、親のクラスターにする。
[[nodiscard]] ClusterBranch BuildClusterBranch(std::span<ClusterSourceTriangle> triangles,
    std::span<const Vector3> positions, std::span<const uint8_t> seams, StaticClusterBuild& output,
    bool preserveXZ, std::span<const uint32_t> skinGroups)
{
    // 最小・最大を求めるための初期値。
    constexpr float limit = (std::numeric_limits<float>::max)();
    ClusterBranch branch;
    branch.bounds.boundsMin = {limit, limit, limit};
    branch.bounds.boundsMax = {-limit, -limit, -limit};
    if (triangles.size() <= STATIC_CLUSTER_LEAF_TRIANGLES) {
        std::sort(triangles.begin(), triangles.end(), [](const auto& a, const auto& b) { return a.ordinal < b.ordinal; });
        for (const auto& tri : triangles) {
            for (uint32_t vertex : tri.indices) {
                const auto& position = positions[vertex];
                ExtendClusterBounds(branch.bounds, position, position);
                branch.indices.push_back(vertex);
            }
        }
        EmitCluster(branch, output);
        return branch;
    }

    // 重心の最小・最大から、広がりが最も大きい軸 (x/y/z) を選ぶ。その軸で半分に分けると、塊が空間的にまとまる。
    std::array<float, 3> low{limit, limit, limit}, high{-limit, -limit, -limit};
    for (const auto& tri : triangles) {
        for (size_t axis = 0; axis < 3; ++axis) {
            low[axis] = (std::min)(low[axis], tri.center[axis]);
            high[axis] = (std::max)(high[axis], tri.center[axis]);
        }
    }
    size_t axis = 0;
    for (size_t i = 1; i < 3; ++i) {
        if (high[i] - low[i] > high[axis] - low[axis]) {
            axis = i;
        }
    }
    // 中央の要素が正しい位置に来るように並べ替える (nth_element: 全部を整列せず、半分に分けるだけで十分なため速い)。
    const size_t middle = triangles.size() / 2;
    std::nth_element(triangles.begin(), triangles.begin() + middle, triangles.end(), [axis](const auto& a, const auto& b) {
        return std::tie(a.center[axis], a.ordinal) < std::tie(b.center[axis], b.ordinal);
    });
    auto left = BuildClusterBranch(triangles.first(middle), positions, seams, output, preserveXZ, skinGroups);
    auto right = BuildClusterBranch(triangles.subspan(middle), positions, seams, output, preserveXZ, skinGroups);
    branch.roots = std::move(left.roots);
    branch.roots.insert(branch.roots.end(), right.roots.begin(), right.roots.end());
    if (left.indices.empty() || right.indices.empty()
        || left.indices.size() + right.indices.size() > STATIC_CLUSTER_MAX_PARENT_TRIANGLES * 3) {
        return branch;
    }

    // 親の境界は子の境界を含み、誤差は子の誤差の大きい方からとする。
    ExtendClusterBounds(branch.bounds, left.bounds.boundsMin, left.bounds.boundsMax);
    ExtendClusterBounds(branch.bounds, right.bounds.boundsMin, right.bounds.boundsMax);
    branch.bounds.error = (std::max)(left.bounds.error, right.bounds.error);
    branch.indices = std::move(left.indices);
    branch.indices.insert(branch.indices.end(), right.indices.begin(), right.indices.end());
    // 子の三角形をまとめて簡略化する。三角形の数が減ったときだけ、親のクラスターとして確定する。誤差は、子の誤差に簡略化の誤差を足して、親が子より小さくならないようにする。
    const size_t fineCount = branch.indices.size();
    const float error = SimplifyCluster(branch.indices, positions, seams, preserveXZ, skinGroups);
    if (branch.indices.empty() || !std::isfinite(error)) {
        branch.indices.clear();
    } else if (branch.indices.size() < fineCount) {
        branch.bounds.error = std::nextafter(branch.bounds.error + error, std::numeric_limits<float>::infinity());
        if (std::isfinite(branch.bounds.error)) {
            EmitCluster(branch, output);
        }
        else {
            branch.indices.clear();
        }
    }
    return branch;
}

// 位置・インデックスからクラスター LOD の木を作る共通処理。三角形が少なすぎる・多すぎる・入力が不正なら false。
// protectedVertices は動かせない頂点、preserveXZ は水面用 (上下の向きを保つ)、skinGroups はスキニング用の骨の組み合わせの番号。
bool BuildClusterLod(std::span<const Vector3> positions, std::span<const uint32_t> indices,
    std::span<const uint8_t> protectedVertices, bool preserveXZ, StaticClusterBuild& output,
    std::span<const uint32_t> skinGroups = {})
{
    const size_t triangleCount = indices.size() / 3;
    if (indices.size() % 3 != 0 || triangleCount <= STATIC_CLUSTER_LEAF_TRIANGLES
        || triangleCount > STATIC_CLUSTER_MAX_SOURCE_TRIANGLES || positions.size() > indices.size()
        || (!protectedVertices.empty() && protectedVertices.size() != positions.size())) {
        return false;
    }

    std::vector<uint32_t> orderedVertices(positions.size());
    std::iota(orderedVertices.begin(), orderedVertices.end(), 0u);
    // 位置が同じ頂点を見つけるため、位置の辞書順で並べる。非有限の座標があれば拒否する。
    const auto positionKey = [&](uint32_t index) {
        const auto& pos = positions[index];
        return std::tie(pos.x, pos.y, pos.z);
    };
    for (const auto& position : positions) {
        if (!math::IsFinite(position)) {
            return false;
        }
    }
    std::sort(orderedVertices.begin(), orderedVertices.end(), [&](uint32_t a, uint32_t b) {
        return positionKey(a) < positionKey(b);
    });
    std::vector<uint8_t> seams(positions.size());
    if (!protectedVertices.empty()) {
        std::copy(protectedVertices.begin(), protectedVertices.end(), seams.begin());
    }
    // 位置が同じ頂点は、UV の継ぎ目や法線の角 (ハードエッジ) かもしれない。つながり方が違っても、形が崩れないよう動かせない頂点 (継ぎ目) として扱う。
    for (size_t i = 1; i < orderedVertices.size(); ++i) {
        const uint32_t a = orderedVertices[i - 1], b = orderedVertices[i];
        if (positionKey(a) == positionKey(b)) {
            seams[a] = seams[b] = 1;
        }
    }

    // 三角形ごとに重心を求め、範囲外のインデックスを拒否する。
    std::vector<ClusterSourceTriangle> source;
    source.reserve(triangleCount);
    for (size_t i = 0; i < indices.size(); i += 3) {
        const ClusterTriangle triangle{indices[i], indices[i + 1], indices[i + 2]};
        Vector3 center{};
        for (uint32_t vertex : triangle) {
            if (vertex >= positions.size()) {
                return false;
            }
            center += positions[vertex] * (1.0f / 3.0f);
        }
        source.push_back({triangle, {center.x, center.y, center.z}, i / 3});
    }
    // 一時の入れ物に作って、成功してから出力へ移す (失敗時に出力を壊さないため)。簡略化が何も起きなかったときは、LOD にする意味が無いので false。
    StaticClusterBuild staged;
    static_cast<void>(BuildClusterBranch(source, positions, seams, staged, preserveXZ, skinGroups));
    if (!preserveXZ && staged.indices.size() == indices.size()) {
        return false;
    }
    output = std::move(staged);
    return true;
}

} // namespace

// 静的メッシュ (骨で動かないもの) のクラスター LOD を作る。
bool BuildStaticClusterLod(std::span<const Vertex> vertices, std::span<const uint32_t> indices,
    StaticClusterBuild& output)
{
    if (vertices.size() > indices.size() || indices.size() / 3 > STATIC_CLUSTER_MAX_SOURCE_TRIANGLES) {
        return false;
    }
    std::vector<Vector3> positions;
    positions.reserve(vertices.size());
    for (const auto& vertex : vertices) {
        positions.push_back(vertex.position);
    }
    return BuildClusterLod(positions, indices, {}, false, output);
}

// スキニングメッシュのクラスター LOD を作る。頂点の骨の影響 (番号と重み) が同じものを同じ組として番号を付け、違う組の頂点は統合しないようにする。
// 重みが負・非有限、骨番号が 128 以上、重みの合計が 1 でないものは不正として拒否する。
bool BuildStaticClusterLod(std::span<const SkinnedVertex> vertices, std::span<const uint32_t> indices,
    StaticClusterBuild& output)
{
    if (vertices.size() > indices.size() || indices.size() / 3 > STATIC_CLUSTER_MAX_SOURCE_TRIANGLES) {
        return false;
    }
    using Influence = std::pair<uint32_t, float>;
    std::map<std::array<Influence, 4>, uint32_t> uniqueGroups;
    std::vector<Vector3> positions;
    std::vector<uint32_t> groups;
    positions.reserve(vertices.size());
    groups.reserve(vertices.size());
    for (const auto& vertex : vertices) {
        std::array<Influence, 4> influences{};
        float totalWeight = 0.0f;
        for (size_t i = 0; i < influences.size(); ++i) {
            const float weight = vertex.boneWeights[i];
            if (!std::isfinite(weight) || weight < 0.0f || vertex.boneIndices[i] >= 128u) {
                return false;
            }
            totalWeight += weight;
            if (weight > 0.0f) {
                influences[i] = {vertex.boneIndices[i], weight};
            }
        }
        if (std::abs(totalWeight - 1.0f) > 1.0e-6f) {
            return false;
        }
        std::sort(influences.begin(), influences.end());
        const auto [group, inserted] = uniqueGroups.try_emplace(influences, static_cast<uint32_t>(uniqueGroups.size()));
        static_cast<void>(inserted);
        positions.push_back(vertex.position);
        groups.push_back(group->second);
    }
    return BuildClusterLod(positions, indices, {}, false, output, groups);
}

// 水面メッシュのクラスターを作る。作ったノードごとに、子孫の先頭と、描画に使うインデックスの範囲 (開始・個数) を持たせて返す。
bool BuildWaterSurfaceClusters(std::span<const WaterVertex> vertices, std::span<const uint32_t> indices,
    std::span<const uint8_t> protectedVertices, std::vector<WaterSurfaceCluster>& outClusters,
    std::vector<uint32_t>& outIndices)
{
    if (indices.size() / 3 <= STATIC_CLUSTER_LEAF_TRIANGLES
        || indices.size() / 3 > STATIC_CLUSTER_MAX_SOURCE_TRIANGLES || vertices.size() > indices.size()) {
        return false;
    }
    std::vector<Vector3> positions;
    positions.reserve(vertices.size());
    for (const auto& vertex : vertices) {
        positions.push_back(vertex.position);
    }
    StaticClusterBuild hierarchy;
    if (!BuildClusterLod(positions, indices, protectedVertices, true, hierarchy)) {
        return false;
    }

    std::vector<WaterSurfaceCluster> clusters(hierarchy.nodes.size());
    for (uint32_t i = 0; i < clusters.size(); ++i) {
        clusters[i].firstDescendant = i;
    }
    for (uint32_t i = 0; i < clusters.size(); ++i) {
        const auto& node = hierarchy.nodes[i];
        auto& cluster = clusters[i];
        cluster.boundsMin = node.boundsMin;
        cluster.boundsMax = node.boundsMax;
        cluster.error = node.error;
        if (node.parent != UINT32_MAX) {
            auto& first = clusters[node.parent].firstDescendant;
            first = (std::min)(first, cluster.firstDescendant);
        }
    }
    std::vector<uint32_t> orderedIndices;
    orderedIndices.reserve(hierarchy.indices.size());
    // Contiguous leaf ranges merge into a single draw when all fine clusters are visible.
    // 葉のクラスターを先に連続して並べる。全部の細かいクラスターが見えるときは、連続した範囲を 1 回の描画にまとめられる。
    for (bool leaves : {true, false}) {
        size_t begin = 0;
        for (const auto& range : hierarchy.ranges) {
            auto& cluster = clusters[range.node];
            if ((cluster.firstDescendant == range.node) == leaves) {
                cluster.startIndex = static_cast<uint32_t>(orderedIndices.size());
                cluster.indexCount = static_cast<uint32_t>(range.endIndex - begin);
                orderedIndices.insert(orderedIndices.end(), hierarchy.indices.begin() + begin,
                    hierarchy.indices.begin() + range.endIndex);
            }
            begin = range.endIndex;
        }
    }
    outClusters = std::move(clusters);
    outIndices = std::move(orderedIndices);
    return true;
}

} // namespace fbzz::renderer
