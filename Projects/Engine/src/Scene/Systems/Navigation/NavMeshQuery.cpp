/// @file    NavMeshQuery.cpp
/// @brief   NavigationSystem と EditorBus が共有する NavMesh クエリ (経路・Funnel・高さ)。
/// @author  Hasegawa Jin
/// @date    2026-08-14
#include "Engine/Scene/Systems/Navigation/NavMeshQuery.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <functional>
#include <queue>
#include <utility>
#include <vector>

namespace fbzz::scene {

namespace {

/// @note XZ 平面上の符号付き面積の 2 倍。
float TriArea2(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c)
{
    return (b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z);
}

bool NearlyEqualXZ(const math::Vector3& a, const math::Vector3& b)
{
    constexpr float kEps = 0.0001f;
    return std::abs(a.x - b.x) < kEps && std::abs(a.z - b.z) < kEps;
}

} // namespace

int FindNearestPolygon(const NavMesh& navMesh, const math::Vector3& pos)
{
    return navMesh.FindNearestPolygon(pos, FLT_MAX);
}

namespace {
/// A* 探索の作業状態。
/// @note decrease-key の代わりに更新後の候補を積み、確定済みの古い候補を pop 時に読み捨てる。
struct PolygonPathSearch {
    using OpenEntry = std::pair<float, int>;

    const NavMesh& navMesh; ///< 探索対象。
    const NavPathFilter& filter; ///< 通行条件。
    int goalPoly; ///< 目標のポリゴン。
    std::vector<float> gScore; ///< 始点からの確定コスト。
    std::vector<int> cameFrom; ///< 経路の 1 つ前のポリゴン。-1 は始点。
    std::vector<uint8_t> closed; ///< 確定済みのポリゴン。
    /// 優先度は fScore、同値ならポリゴンの添字。
    std::priority_queue<OpenEntry, std::vector<OpenEntry>, std::greater<OpenEntry>> open;

    PolygonPathSearch(const NavMesh& mesh, const NavPathFilter& pathFilter, int goal)
        : navMesh(mesh), filter(pathFilter), goalPoly(goal),
          gScore(mesh.Polygons().size(), FLT_MAX), cameFrom(mesh.Polygons().size(), -1),
          closed(mesh.Polygons().size(), 0) {}

    /// @brief 2 つのポリゴンの中心間の距離。
    float Heuristic(int a, int b) const
    {
        return (navMesh.Polygons()[static_cast<size_t>(a)].Center()
              - navMesh.Polygons()[static_cast<size_t>(b)].Center()).Length();
    }
    /// @brief エリアタイプのコストを取得する。areaCosts が nullptr のとき 1.0f を返す。
    float AreaCost(int areaType) const
    {
        if (!filter.areaCosts) {
            return 1.0f;
        }
        const float c = filter.areaCosts[areaType < 0 ? 0 : (areaType > 31 ? 31 : areaType)];
        return c > 0.0f ? c : 1.0f;
    }
    /// @brief areaMask でポリゴンが通過可能かチェックする。
    bool CanTraverse(int polyIdx) const
    {
        if (filter.areaMask == -1) {
            return true;
        }
        const int at = navMesh.Polygons()[static_cast<size_t>(polyIdx)].areaType;
        return (filter.areaMask & (1 << (at & 31))) != 0;
    }
    /// @brief current から to へ cost で進めるとき、より安ければ確定コストと経路を更新して候補へ積む。
    void Relax(int current, int to, float cost)
    {
        const float tentativeG = gScore[static_cast<size_t>(current)] + cost;
        if (tentativeG < gScore[static_cast<size_t>(to)]) {
            gScore[static_cast<size_t>(to)] = tentativeG;
            cameFrom[static_cast<size_t>(to)] = current;
            open.push({ tentativeG + Heuristic(to, goalPoly), to });
        }
    }
    /// @brief 隣接ポリゴンを展開する。
    void ExpandPortals(int current)
    {
        for (const auto& portal : navMesh.Polygons()[static_cast<size_t>(current)].portals) {
            const int nb = portal.neighbor;
            if (closed[static_cast<size_t>(nb)]) {
                continue;
            }
            if (!CanTraverse(nb)) {
                continue;
            }
            const float edgeCost = Heuristic(current, nb) * AreaCost(navMesh.Polygons()[static_cast<size_t>(nb)].areaType);
            Relax(current, nb, edgeCost);
        }
    }
    /// @brief オフメッシュリンクをグラフエッジとして展開する。
    void ExpandOffMeshLinks(int current)
    {
        for (const size_t linkIndex : navMesh.OffMeshLinksFrom(static_cast<size_t>(current))) {
            const auto& link = navMesh.OffMeshLinks()[linkIndex];
            // agentTypeMask フィルタ: -1 は全 Agent 通過可
            if (link.agentTypeMask != -1 && !(link.agentTypeMask & (1 << (filter.agentTypeId & 31)))) {
                continue;
            }
            const float cost = (link.posB - link.posA).Length();
            TryLink(current, link.polyA, link.polyB, cost);
            if (link.bidirectional) {
                TryLink(current, link.polyB, link.polyA, cost);
            }
        }
    }
    /// @brief リンクの from が current で、to が未確定かつ通過可能なら Relax する。
    void TryLink(int current, int from, int to, float cost)
    {
        if (from != current || closed[static_cast<size_t>(to)]) {
            return;
        }
        if (!CanTraverse(to)) {
            return;
        }
        Relax(current, to, cost);
    }
    /// @brief 目標から cameFrom をたどって始点からの経路を作る。
    void ReconstructPath(int current, std::vector<int>& outPath) const
    {
        outPath.clear();
        for (int node = current; node != -1; node = cameFrom[static_cast<size_t>(node)]) {
            outPath.push_back(node);
        }
        std::reverse(outPath.begin(), outPath.end());
    }
};
} // namespace

bool FindPolygonPath(const NavMesh& navMesh, int startPoly, int goalPoly, std::vector<int>& outPath,
                     const NavPathFilter& filter)
{
    if (startPoly == goalPoly) {
        outPath = {startPoly};
        return true;
    }

    PolygonPathSearch search(navMesh, filter, goalPoly);
    search.gScore[static_cast<size_t>(startPoly)] = 0.0f;
    search.open.push({ search.Heuristic(startPoly, goalPoly), startPoly });

    while (!search.open.empty()) {
        const int current = search.open.top().second;
        search.open.pop();
        if (search.closed[static_cast<size_t>(current)]) {
            continue;
        }

        if (current == goalPoly) {
            search.ReconstructPath(current, outPath);
            return true;
        }

        search.closed[static_cast<size_t>(current)] = 1;
        search.ExpandPortals(current);
        search.ExpandOffMeshLinks(current);
    }
    return false;
}

namespace {
/// 経路の 1 本の境界を、進行方向に対して左右へ並べ直したもの。
struct ChannelPortal {
    math::Vector3 left, right; ///< 進行方向基準の左端と右端。
};

/// @brief 各境界の Portal を進行方向基準の左右へ並べ直して、始点から終点までのチャンネルを作る。
std::vector<ChannelPortal> BuildChannel(const NavMesh& navMesh, const std::vector<int>& polyPath,
                                        const math::Vector3& startPos, const math::Vector3& goalPos)
{
    std::vector<ChannelPortal> channel;
    channel.push_back({ startPos, startPos });

    for (size_t i = 0; i + 1 < polyPath.size(); ++i) {
        const NavMeshPolygon& cur = navMesh.Polygons()[static_cast<size_t>(polyPath[i])];
        const NavMeshPolygon& nxt = navMesh.Polygons()[static_cast<size_t>(polyPath[i + 1])];

        const NavMeshPolygon::Portal* found = nullptr;
        for (const auto& portal : cur.portals) {
            if (portal.neighbor == polyPath[i + 1]) {
                found = &portal;
                break;
            }
        }
        if (!found) {
            const math::Vector3 mid = math::Vector3::Lerp(cur.Center(), nxt.Center(), 0.5f);
            channel.push_back({ mid, mid });
            continue;
        }

        math::Vector3 travelDir = nxt.Center() - cur.Center();
        travelDir.y = 0.0f;
        const math::Vector3 leftDir = { -travelDir.z, 0.0f, travelDir.x };
        const math::Vector3 mid = (found->left + found->right) * 0.5f;
        const bool aIsLeft = math::Vector3::Dot(found->left - mid, leftDir) >
                             math::Vector3::Dot(found->right - mid, leftDir);
        channel.push_back(aIsLeft ? ChannelPortal{ found->left, found->right }
                                  : ChannelPortal{ found->right, found->left });
    }
    channel.push_back({ goalPos, goalPos });
    return channel;
}

/// 漏斗法の頂点と、左右の端点。
struct Funnel {
    math::Vector3 apex, left, right; ///< 頂点と左右の端点。
    size_t apexIndex = 0, leftIndex = 0, rightIndex = 0; ///< それぞれが取った channel の添字。

    /// @brief 点を新しい頂点にして、左右の端点を頂点へ戻す。
    void Restart(math::Vector3 point, size_t index)
    {
        apex = point;
        apexIndex = index;
        left = apex;
        right = apex;
        leftIndex = apexIndex;
        rightIndex = apexIndex;
    }
};

/// @brief 漏斗法で、ポータルの左右の端点を絞り込みながら、最短の折れ線の角を result へ足す。
/// @see http://digestingduck.blogspot.com/2010/03/simple-stupid-funnel-algorithm.html Mikko Mononen, "Simple Stupid Funnel Algorithm"
void CollectFunnelCorners(const std::vector<ChannelPortal>& channel, std::vector<math::Vector3>& result)
{
    // 頂点・左端・右端の初期値を、最初の通路から取る。
    Funnel funnel;
    funnel.apex  = channel[0].left;
    funnel.left  = channel[0].left;
    funnel.right = channel[0].right;

    for (size_t i = 1; i < channel.size(); ++i) {
        const math::Vector3& cl = channel[i].left;
        const math::Vector3& cr = channel[i].right;

        // 右の端を狭められるなら更新する。左の端と交差したら、左を経路の点にして、そこからやり直す。
        if (TriArea2(funnel.apex, funnel.right, cr) <= 0.0f) {
            if (NearlyEqualXZ(funnel.apex, funnel.right) || TriArea2(funnel.apex, funnel.left, cr) > 0.0f) {
                funnel.right = cr;
                funnel.rightIndex = i;
            } else {
                result.push_back(funnel.left);
                funnel.Restart(funnel.left, funnel.leftIndex);
                i = funnel.apexIndex;
                continue;
            }
        }

        // 左の端も同じように狭める。右の端と交差したら、右を経路の点にして、そこからやり直す。
        if (TriArea2(funnel.apex, funnel.left, cl) >= 0.0f) {
            if (NearlyEqualXZ(funnel.apex, funnel.left) || TriArea2(funnel.apex, funnel.right, cl) < 0.0f) {
                funnel.left = cl;
                funnel.leftIndex = i;
            } else {
                result.push_back(funnel.right);
                funnel.Restart(funnel.right, funnel.rightIndex);
                i = funnel.apexIndex;
                continue;
            }
        }
    }
}
} // namespace

std::vector<math::Vector3> BuildFunnelPath(const NavMesh& navMesh, const std::vector<int>& polyPath,
                                            const math::Vector3& startPos, const math::Vector3& goalPos)
{
    std::vector<math::Vector3> result;
    result.push_back(startPos);

    // 経路のポリゴンが 1 つ以下なら、境界を通らないので始点と終点を直接結ぶ。
    if (polyPath.size() <= 1) {
        result.push_back(goalPos);
        return result;
    }

    // チャンネル構築: 各境界の Portal を進行方向基準の左右へ並べ直す
    const std::vector<ChannelPortal> channel = BuildChannel(navMesh, polyPath, startPos, goalPos);
    CollectFunnelCorners(channel, result);

    result.push_back(goalPos);
    return result;
}

namespace {

float SampleHeightWithin(const NavMesh& navMesh, const math::Vector3& pos, float distanceLimit)
{
    constexpr float NO_HEIGHT = -1e7f;
    constexpr float MIN_TRIANGLE_AREA = 1e-6f;
    const int polyIdx = navMesh.FindNearestPolygon(pos, distanceLimit);
    if (polyIdx < 0) {
        return NO_HEIGHT;
    }

    // 凸ポリゴンを三角形へ分け、点を含む面の頂点から高さを補間する。
    const NavMeshPolygon& poly = navMesh.Polygons()[static_cast<size_t>(polyIdx)];
    const size_t n = poly.vertices.size();
    for (size_t i = 1; i + 1 < n; ++i) {
        const math::Vector3& a = poly.vertices[0];
        const math::Vector3& b = poly.vertices[i];
        const math::Vector3& c = poly.vertices[i + 1];
        const float d1 = (pos.x - b.x) * (a.z - b.z) - (a.x - b.x) * (pos.z - b.z);
        const float d2 = (pos.x - c.x) * (b.z - c.z) - (b.x - c.x) * (pos.z - c.z);
        const float d3 = (pos.x - a.x) * (c.z - a.z) - (c.x - a.x) * (pos.z - a.z);
        const bool hasNegativeSide = d1 < 0.0f || d2 < 0.0f || d3 < 0.0f;
        const bool hasPositiveSide = d1 > 0.0f || d2 > 0.0f || d3 > 0.0f;
        if (hasNegativeSide && hasPositiveSide) {
            continue;
        }
        const float denom = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
        if (std::abs(denom) < MIN_TRIANGLE_AREA) {
            continue;
        }
        const float wa = ((b.z - c.z) * (pos.x - c.x) + (c.x - b.x) * (pos.z - c.z)) / denom;
        const float wb = ((c.z - a.z) * (pos.x - c.x) + (a.x - c.x) * (pos.z - c.z)) / denom;
        return a.y * wa + b.y * wb + c.y * (1.0f - wa - wb);
    }
    return poly.Center().y;
}

} // namespace

float NavMesh::SampleHeight(const math::Vector3& pos) const
{
    constexpr float SAMPLE_DISTANCE_LIMIT = 1e30f;
    return SampleHeightWithin(*this, pos, SAMPLE_DISTANCE_LIMIT);
}

float SampleNavMeshHeight(const NavMesh& navMesh, const math::Vector3& pos)
{
    return SampleHeightWithin(navMesh, pos, FLT_MAX);
}

} // namespace fbzz::scene
