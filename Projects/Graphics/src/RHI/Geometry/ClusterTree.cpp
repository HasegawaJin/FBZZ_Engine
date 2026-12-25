/// @file    ClusterTree.cpp
/// @brief   三角形を空間で 2 つずつに分けた木を作り、下の枝から順に簡略化してクラスター LOD にする。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include "ClusterTree.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <execution>
#include <limits>
#include <utility>
#include <vector>

namespace fbzz::renderer::cluster_detail {
namespace {

using math::Vector3;

/// スレッドで手分けする深さ。枝は 1 段ごとに 2 倍に増えるので、4 段で 16 本になる。
/// 実際のメッシュ (1,000〜12 万三角形) で測ると、これより細かく分けてもスレッドを起こす手間が増えるだけだった。
constexpr size_t SHARED_DEPTH = 4;

/// 三角形の重心。空間で分けるときの並べ替えに使う。
struct TriangleCenter {
    std::array<float, 3> position;  ///< 重心の xyz。
    uint32_t ordinal;  ///< 元の三角形の番号。
};

/// 木の節。下の段の同じ添字の 2 倍と、その隣が子になる。
struct TreeNode {
    std::span<TriangleCenter> triangles;  ///< この枝の三角形。葉より下の段では空。
    ClusterMesh mesh;  ///< 簡略化したこの枝の形状。上の枝へまとめられないときは空。
    StaticClusterNode bounds;  ///< この枝を囲む箱と誤差。
    bool emitted = false;  ///< クラスターとして出力するか。
    std::atomic<uint32_t> finishedChildren{0};  ///< 作り終えた子の数。2 つ目を終えたスレッドがこの節を作る。
};

/// 何も含まない境界の箱を返す。
[[nodiscard]] StaticClusterNode MakeEmptyBounds()
{
    constexpr float LIMIT = (std::numeric_limits<float>::max)();
    StaticClusterNode bounds;
    bounds.boundsMin = {LIMIT, LIMIT, LIMIT};
    bounds.boundsMax = {-LIMIT, -LIMIT, -LIMIT};
    return bounds;
}

/// 境界の箱を、別の箱を含むように広げる。
void ExtendBounds(StaticClusterNode& bounds, const Vector3& low, const Vector3& high)
{
    bounds.boundsMin = {(std::min)(bounds.boundsMin.x, low.x), (std::min)(bounds.boundsMin.y, low.y),
        (std::min)(bounds.boundsMin.z, low.z)};
    bounds.boundsMax = {(std::max)(bounds.boundsMax.x, high.x), (std::max)(bounds.boundsMax.y, high.y),
        (std::max)(bounds.boundsMax.z, high.z)};
}

/// 重心の広がりが最も大きい軸を返す。その軸で分けると、三角形が空間的にまとまる。
[[nodiscard]] size_t FindWidestAxis(std::span<const TriangleCenter> triangles)
{
    constexpr float LIMIT = (std::numeric_limits<float>::max)();
    std::array<float, 3> low{LIMIT, LIMIT, LIMIT};
    std::array<float, 3> high{-LIMIT, -LIMIT, -LIMIT};
    for (const TriangleCenter& triangle : triangles) {
        for (size_t axis = 0; axis < 3; ++axis) {
            low[axis] = (std::min)(low[axis], triangle.position[axis]);
            high[axis] = (std::max)(high[axis], triangle.position[axis]);
        }
    }
    size_t widest = 0;
    for (size_t axis = 1; axis < 3; ++axis) {
        if (high[axis] - low[axis] > high[widest] - low[widest]) {
            widest = axis;
        }
    }
    return widest;
}

/// 2 つの枝の形状を 1 つにまとめる。頂点の表はどちらも昇順なので、先頭から突き合わせて番号を振り直す。
[[nodiscard]] ClusterMesh MergeMeshes(const ClusterMesh& left, const ClusterMesh& right)
{
    ClusterMesh merged;
    merged.vertices.reserve(left.vertices.size() + right.vertices.size());
    std::vector<uint16_t> leftNumbers(left.vertices.size());
    std::vector<uint16_t> rightNumbers(right.vertices.size());
    size_t l = 0;
    size_t r = 0;
    while (l < left.vertices.size() || r < right.vertices.size()) {
        const uint32_t leftVertex = l < left.vertices.size() ? left.vertices[l] : UINT32_MAX;
        const uint32_t rightVertex = r < right.vertices.size() ? right.vertices[r] : UINT32_MAX;
        const auto number = static_cast<uint16_t>(merged.vertices.size());
        merged.vertices.push_back((std::min)(leftVertex, rightVertex));
        if (leftVertex <= rightVertex) {
            leftNumbers[l++] = number;
        }
        if (rightVertex <= leftVertex) {
            rightNumbers[r++] = number;
        }
    }
    merged.triangles.reserve(left.triangles.size() + right.triangles.size());
    for (const LocalTriangle& tri : left.triangles) {
        merged.triangles.push_back({leftNumbers[tri[0]], leftNumbers[tri[1]], leftNumbers[tri[2]]});
    }
    for (const LocalTriangle& tri : right.triangles) {
        merged.triangles.push_back({rightNumbers[tri[0]], rightNumbers[tri[1]], rightNumbers[tri[2]]});
    }
    return merged;
}

/// 1 つのメッシュの木を作る。
/// 用語: 深さは根から数えた段。節は段ごとの配列に並べ、添字だけで親子を引く。
class ClusterTreeBuilder {
public:
    ClusterTreeBuilder(const ClusterSource& source, std::span<const uint32_t> indices)
        : m_source(source), m_indices(indices)
    {
    }

    /// @brief 木を作って出力へ並べる。途中でメモリが足りなくなったら false。
    [[nodiscard]] bool Build(StaticClusterBuild& output)
    {
        MeasureCenters();
        AllocateLevels();
        // 上の数段だけを先に分け、その下の枝をスレッドで手分けする。小さいメッシュは段が少ないので、枝も少なくなる。
        const size_t sharedDepth = (std::min)(SHARED_DEPTH, m_levels.size() - 1);
        for (size_t depth = 0; depth < sharedDepth; ++depth) {
            for (size_t index = 0; index < m_levels[depth].size(); ++index) {
                Split(depth, index);
            }
        }
        BuildSharedBranches(sharedDepth);
        if (m_failed.load(std::memory_order_relaxed)) {
            return false;
        }
        ReserveOutput(output);
        Write(0, 0, output);
        return true;
    }

private:
    /// @brief 三角形ごとの重心を求める。
    void MeasureCenters()
    {
        m_centers.resize(m_indices.size() / 3);
        for (size_t i = 0; i < m_centers.size(); ++i) {
            Vector3 center{};
            for (size_t corner = 0; corner < 3; ++corner) {
                center += m_source.positions[m_indices[i * 3 + corner]] * (1.0f / 3.0f);
            }
            m_centers[i] = {{center.x, center.y, center.z}, static_cast<uint32_t>(i)};
        }
    }

    /// @brief 一番大きい枝が葉の大きさになる深さまで、節の配列を用意する。
    void AllocateLevels()
    {
        m_levels.emplace_back(1).front().triangles = m_centers;
        for (size_t largest = m_centers.size(); largest > CLUSTER_LEAF_TRIANGLES; largest = (largest + 1) / 2) {
            m_levels.emplace_back(m_levels.back().size() * 2);
        }
    }

    /// @brief この深さの枝をスレッドで手分けして作り、できた枝から順に根までまとめる。
    void BuildSharedBranches(size_t depth)
    {
        std::vector<TreeNode>& branches = m_levels[depth];
        const auto build = [&](const TreeNode& branch) {
            // 並列処理の外へ例外を出すとプロセスごと終わるので、メモリ不足は失敗として呼び出し側へ返す。
            try {
                ClusterSimplifier simplifier(m_source);
                const auto index = static_cast<size_t>(&branch - branches.data());
                BuildBranch(simplifier, depth, index);
                ClimbToRoot(simplifier, depth, index);
            } catch (...) {
                m_failed.store(true, std::memory_order_relaxed);
            }
        };
        if (branches.size() == 1) {
            build(branches.front());
            return;
        }
        std::for_each(std::execution::par, branches.begin(), branches.end(), build);
    }

    /// @brief 隣の枝も終わっていれば親を作り、これを根まで繰り返す。隣がまだなら、そちらを作っているスレッドに任せる。
    /// @note 1 段ずつ全部のスレッドを待ち合わせると、小さいメッシュでは待つ時間の方が長くなる。
    void ClimbToRoot(ClusterSimplifier& simplifier, size_t depth, size_t index)
    {
        while (depth > 0) {
            --depth;
            index /= 2;
            // 先に終えた側の書き込みを、後から終えた側が必ず読めるようにする。
            if (m_levels[depth][index].finishedChildren.fetch_add(1, std::memory_order_acq_rel) == 0) {
                return;
            }
            BuildNode(simplifier, depth, index);
        }
    }

    /// @brief 重心の座標が小さい側の半分を左の子へ、残りを右の子へ分ける。座標が同じなら元の番号で決める。
    void Split(size_t depth, size_t index)
    {
        const std::span<TriangleCenter> triangles = m_levels[depth][index].triangles;
        if (triangles.size() <= CLUSTER_LEAF_TRIANGLES) {
            return;
        }
        const size_t axis = FindWidestAxis(triangles);
        const size_t middle = triangles.size() / 2;
        std::nth_element(triangles.begin(), triangles.begin() + middle, triangles.end(),
            [axis](const TriangleCenter& a, const TriangleCenter& b) {
                if (a.position[axis] != b.position[axis]) {
                    return a.position[axis] < b.position[axis];
                }
                return a.ordinal < b.ordinal;
            });
        m_levels[depth + 1][index * 2].triangles = triangles.first(middle);
        m_levels[depth + 1][index * 2 + 1].triangles = triangles.subspan(middle);
    }

    /// @brief この節と、それより下を全部作る。
    void BuildBranch(ClusterSimplifier& simplifier, size_t depth, size_t index)
    {
        if (m_levels[depth][index].triangles.size() > CLUSTER_LEAF_TRIANGLES) {
            Split(depth, index);
            BuildBranch(simplifier, depth + 1, index * 2);
            BuildBranch(simplifier, depth + 1, index * 2 + 1);
        }
        BuildNode(simplifier, depth, index);
    }

    /// @brief 子を作り終えた節を作る。
    /// @note 同じ深さでも三角形の数は 1 つ違うことがある。一番下の段では、上の段がもう葉になっていて空の節が混じる。
    void BuildNode(ClusterSimplifier& simplifier, size_t depth, size_t index)
    {
        TreeNode& node = m_levels[depth][index];
        if (node.triangles.empty()) {
            return;
        }
        if (node.triangles.size() <= CLUSTER_LEAF_TRIANGLES) {
            BuildLeaf(node);
            return;
        }
        BuildParent(simplifier, depth, index);
    }

    /// @brief 葉のクラスターを作る。三角形は元の番号の順に並べる。
    void BuildLeaf(TreeNode& node)
    {
        std::sort(node.triangles.begin(), node.triangles.end(),
            [](const TriangleCenter& a, const TriangleCenter& b) { return a.ordinal < b.ordinal; });
        node.bounds = MakeEmptyBounds();
        std::vector<uint32_t> corners;
        corners.reserve(node.triangles.size() * 3);
        for (const TriangleCenter& triangle : node.triangles) {
            for (size_t corner = 0; corner < 3; ++corner) {
                const uint32_t vertex = m_indices[static_cast<size_t>(triangle.ordinal) * 3 + corner];
                ExtendBounds(node.bounds, m_source.positions[vertex], m_source.positions[vertex]);
                corners.push_back(vertex);
            }
        }
        // 使う頂点を重複のない昇順に並べ、三角形をその中の番号で書き直す。
        std::vector<uint32_t>& vertices = node.mesh.vertices;
        vertices = corners;
        std::sort(vertices.begin(), vertices.end());
        vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());
        node.mesh.triangles.resize(node.triangles.size());
        for (size_t i = 0; i < corners.size(); ++i) {
            node.mesh.triangles[i / 3][i % 3] = static_cast<uint16_t>(
                std::lower_bound(vertices.begin(), vertices.end(), corners[i]) - vertices.begin());
        }
        node.emitted = true;
    }

    /// @brief 2 つの子をまとめて簡略化し、三角形が減ったときだけ親のクラスターにする。
    void BuildParent(ClusterSimplifier& simplifier, size_t depth, size_t index)
    {
        const TreeNode& left = m_levels[depth + 1][index * 2];
        const TreeNode& right = m_levels[depth + 1][index * 2 + 1];
        if (left.mesh.triangles.empty() || right.mesh.triangles.empty()
            || left.mesh.triangles.size() + right.mesh.triangles.size() > CLUSTER_MAX_PARENT_TRIANGLES) {
            return;
        }
        // 親の箱は子の箱を含み、誤差は子の大きい方から始める。
        TreeNode& node = m_levels[depth][index];
        node.bounds = MakeEmptyBounds();
        ExtendBounds(node.bounds, left.bounds.boundsMin, left.bounds.boundsMax);
        ExtendBounds(node.bounds, right.bounds.boundsMin, right.bounds.boundsMax);
        node.bounds.error = (std::max)(left.bounds.error, right.bounds.error);
        node.mesh = MergeMeshes(left.mesh, right.mesh);
        const size_t fineCount = node.mesh.triangles.size();
        const float error = simplifier.Simplify(node.mesh);
        if (std::isfinite(error) && node.mesh.triangles.size() == fineCount) {
            return;
        }
        // 誤差は子の誤差に足して、親が子より小さくならないようにする。
        node.bounds.error = std::nextafter(node.bounds.error + error, std::numeric_limits<float>::infinity());
        node.emitted = !node.mesh.triangles.empty() && std::isfinite(node.bounds.error);
        if (!node.emitted) {
            node.mesh = {};
        }
    }

    /// @brief 出力の大きさを先に確保する。
    void ReserveOutput(StaticClusterBuild& output) const
    {
        size_t clusters = 0;
        size_t triangles = 0;
        for (const std::vector<TreeNode>& nodes : m_levels) {
            for (const TreeNode& node : nodes) {
                clusters += node.emitted ? 1 : 0;
                triangles += node.emitted ? node.mesh.triangles.size() : 0;
            }
        }
        output.nodes.reserve(output.nodes.size() + clusters);
        output.ranges.reserve(output.ranges.size() + clusters);
        output.indices.reserve(output.indices.size() + triangles * 3);
    }

    /// @brief この節より下を、子が親より前に来る順で出力へ並べる。
    void Write(size_t depth, size_t index, StaticClusterBuild& output)
    {
        const TreeNode& node = m_levels[depth][index];
        const size_t firstOrphan = m_orphans.size();
        if (node.triangles.size() > CLUSTER_LEAF_TRIANGLES) {
            Write(depth + 1, index * 2, output);
            Write(depth + 1, index * 2 + 1, output);
        }
        if (!node.emitted) {
            return;
        }
        // この枝の、まだ親を持たないクラスターの親になる。
        const auto id = static_cast<uint32_t>(output.nodes.size());
        for (size_t i = firstOrphan; i < m_orphans.size(); ++i) {
            output.nodes[m_orphans[i]].parent = id;
        }
        m_orphans.resize(firstOrphan);
        m_orphans.push_back(id);
        output.nodes.push_back(node.bounds);
        for (const LocalTriangle& tri : node.mesh.triangles) {
            for (const uint16_t vertex : tri) {
                output.indices.push_back(node.mesh.vertices[vertex]);
            }
        }
        output.ranges.push_back({output.indices.size(), id});
    }

    ClusterSource m_source;  ///< メッシュ全体で共通の入力。
    std::span<const uint32_t> m_indices;  ///< 三角形の頂点番号。
    std::vector<TriangleCenter> m_centers;  ///< 三角形の重心。分けるたびに、枝ごとの範囲へ並べ替わる。
    std::vector<std::vector<TreeNode>> m_levels;  ///< 深さごとの節。
    std::vector<uint32_t> m_orphans;  ///< 出力したうち、まだ親を持たないクラスターの番号。
    std::atomic<bool> m_failed{false};  ///< どれかのスレッドでメモリが足りなくなったか。
};

} // namespace

bool BuildClusterTree(const ClusterSource& source, std::span<const uint32_t> indices, StaticClusterBuild& output)
{
    return ClusterTreeBuilder(source, indices).Build(output);
}

} // namespace fbzz::renderer::cluster_detail
