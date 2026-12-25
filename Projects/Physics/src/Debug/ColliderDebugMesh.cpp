/// @file    ColliderDebugMesh.cpp
/// @brief   三角形メッシュの輪郭と面の格子、および凸包の稜線を線分にする。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "ColliderDebugGeometryDetail.hpp"
#include <Physics/Collision/BroadPhase/BVHNode.hpp>
#include <Physics/Collision/Shapes/ConvexHullCollider.hpp>
#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <queue>
#include <tuple>
#include <utility>

namespace fbzz::physics::collider_debug_detail
{
    namespace
    {
        /// @brief 視点から離れていても、大きさのこの倍数までは面の格子を出す。遠くの大きな地形が輪郭だけにならないようにする。
        constexpr float SURFACE_RADIUS_PER_EXTENT = 3.0f;
        constexpr float MIN_EDGE_PER_DISTANCE = 0.02f; ///< 視点からの距離 1 m あたり、これより短い格子の線は出さない [m]。遠くの細かいメッシュが塗りつぶしに見えるのを防ぐ。
        constexpr float FLAT_EDGE_COSINE = 0.9995f; ///< 隣り合う面の法線の内積がこれより大きければ、同じ平面とみなす (およそ 1.8 度)。

        /// @brief 三角形の辺を格子の線として足す。隣の三角形も同じ辺を逆向きに持つので、片方の向きだけを出して重複を避ける。
        /// @note 片側にしか三角形が無い辺は輪郭が描くため、ここで抜けてもよい。
        /// @param[in] minLength これより短い線は出さない [m]。
        void AppendSurfaceEdges(ColliderDebugGeometry& surface, const Triangle& triangle, float minLength)
        {
            for (std::size_t corner = 0; corner < 3; ++corner)
            {
                const math::Vector3& from = triangle.v[corner];
                const math::Vector3& to = triangle.v[(corner + 1) % 3];
                const bool ownsEdge = std::tie(from.x, from.y, from.z) < std::tie(to.x, to.y, to.z);
                if (ownsEdge && (to - from).LengthSq() >= minLength * minLength) {
                    AppendLine(surface, from, to);
                }
            }
        }

        float DistanceSquaredToBounds(const math::Vector3& point, const AABB& bounds)
        {
            const float distanceX = std::max({bounds.min.x - point.x, 0.0f, point.x - bounds.max.x});
            const float distanceY = std::max({bounds.min.y - point.y, 0.0f, point.y - bounds.max.y});
            const float distanceZ = std::max({bounds.min.z - point.z, 0.0f, point.z - bounds.max.z});
            return distanceX * distanceX + distanceY * distanceY + distanceZ * distanceZ;
        }

        /// @brief 視点に近い三角形から順に、上限に届くまで面の格子を出す。
        /// @note 深さ優先で子をたどると、先に入った枝が上限を使い切って手前に抜けができる。木全体で最も近いノードから開く。
        void AppendNearestSurface(ColliderDebugGeometry& surface, const TriangleMeshCollider& mesh, const ColliderDebugView& view)
        {
            const BVHTree& bvh = mesh.GetBVH();
            const float radius = std::max(view.surfaceRadius, mesh.GetAABB().Extents().Length() * SURFACE_RADIUS_PER_EXTENT);
            using PendingNode = std::pair<float, int>;
            std::priority_queue<PendingNode, std::vector<PendingNode>, std::greater<>> pending;
            const auto push = [&](int index) {
                if (index < 0 || index >= static_cast<int>(bvh.nodes.size())) {
                    return;
                }
                const AABB& bounds = bvh.nodes[static_cast<std::size_t>(index)].aabb;
                const float distanceSquared = DistanceSquaredToBounds(view.cameraPosition, bounds);
                if (distanceSquared > radius * radius) {
                    return;
                }
                if (view.frustum && !view.frustum->IntersectsAABB(bounds.Center(), bounds.Extents())) {
                    return;
                }
                pending.emplace(distanceSquared, index);
            };

            push(0);
            while (!pending.empty() && surface.lines.size() < MAX_SURFACE_LINES)
            {
                const float distance = std::sqrt(pending.top().first);
                const BVHNode& node = bvh.nodes[static_cast<std::size_t>(pending.top().second)];
                pending.pop();
                if (!node.IsLeaf()) {
                    push(node.left);
                    push(node.right);
                    continue;
                }
                // 丸い形は角が無く輪郭が出ない。細かくても格子を残して、形が消えないようにする。
                const float minLength = mesh.GetOutlineEdges().empty() ? 0.0f : distance * MIN_EDGE_PER_DISTANCE;
                for (const uint32_t index : node.triIndices) {
                    if (index < bvh.triangles.size()) {
                        AppendSurfaceEdges(surface, bvh.triangles[index], minLength);
                    }
                }
            }
        }

        /// @brief 視点を使わずに、上限に収まる間隔で全体の三角形から選んで出す。
        void AppendUniformSurface(ColliderDebugGeometry& surface, const std::vector<Triangle>& triangles)
        {
            // 辺の半分は隣の三角形が出すので、三角形 1 枚あたりの線は 1.5 本になる。
            const std::size_t budget = MAX_SURFACE_LINES * 2 / 3;
            const std::size_t stride = (triangles.size() + budget - 1) / budget;
            for (std::size_t index = 0; index < triangles.size(); index += std::max<std::size_t>(stride, 1)) {
                AppendSurfaceEdges(surface, triangles[index], 0.0f);
            }
        }
    }

    ColliderDebugGeometry BuildMeshGeometry(const TriangleMeshCollider& mesh, const ColliderDebugView& view)
    {
        const BVHTree& bvh = mesh.GetBVH();
        ColliderDebugGeometry geometry;
        if (bvh.nodes.empty() || bvh.triangles.empty()) {
            return geometry;
        }

        // 輪郭の稜線は、目立つ順に並んでいる。多すぎるときは後ろの細かい角から落とす。
        const auto& outlineEdges = mesh.GetOutlineEdges();
        const std::size_t outlineCount = std::min(outlineEdges.size(), MAX_OUTLINE_LINES);
        geometry.lines.reserve(outlineCount);
        for (std::size_t index = 0; index < outlineCount; ++index)
        {
            const MeshOutlineEdge& edge = outlineEdges[index];
            const Triangle& triangle = bvh.triangles[edge.triangle];
            AppendLine(geometry, triangle.v[edge.corner], triangle.v[(edge.corner + 1) % 3]);
        }
        geometry.outlineLineCount = geometry.lines.size();

        ColliderDebugGeometry surface;
        if (view.enabled) {
            AppendNearestSurface(surface, mesh, view);
        }
        else {
            AppendUniformSurface(surface, bvh.triangles);
        }
        geometry.lines.insert(geometry.lines.end(), surface.lines.begin(), surface.lines.end());
        return geometry;
    }

    ColliderDebugGeometry BuildConvexHullGeometry(const ConvexHullCollider& hull)
    {
        ColliderDebugGeometry geometry;
        const auto& vertices = hull.GetWorldVertices();
        const auto& faces = hull.GetFaces();
        if (vertices.empty()) {
            return geometry;
        }
        if (faces.empty()) {
            return BuildBoundsGeometry(hull);
        }

        /// 面 1 枚が持つ辺 1 本。同じ辺を持つ 2 枚の面を、並べ替えて隣どうしにする。
        struct FaceEdge
        {
            uint32_t low = 0; ///< 小さい方の頂点番号。
            uint32_t high = 0; ///< 大きい方の頂点番号。
            math::Vector3 normal; ///< この辺を持つ面の法線。
        };
        std::vector<FaceEdge> edges;
        edges.reserve(faces.size() * 3);
        for (const auto& face : faces)
        {
            if (face[0] >= vertices.size() || face[1] >= vertices.size() || face[2] >= vertices.size()) {
                continue;
            }
            const math::Vector3 normal = math::Vector3::Cross(vertices[face[1]] - vertices[face[0]], vertices[face[2]] - vertices[face[0]])
                .NormalizedOr(math::Vector3::ZERO);
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const uint32_t start = face[corner];
                const uint32_t end = face[(corner + 1) % 3];
                edges.push_back({std::min(start, end), std::max(start, end), normal});
            }
        }
        std::sort(edges.begin(), edges.end(), [](const FaceEdge& a, const FaceEdge& b) {
            return std::tie(a.low, a.high) < std::tie(b.low, b.high);
        });

        for (std::size_t begin = 0; begin < edges.size();)
        {
            std::size_t end = begin + 1;
            while (end < edges.size() && edges[end].low == edges[begin].low && edges[end].high == edges[begin].high) {
                ++end;
            }
            // 平らな面を三角形へ割った線は、形の角ではないので出さない。
            const bool flat = end - begin == 2
                && math::Vector3::Dot(edges[begin].normal, edges[begin + 1].normal) > FLAT_EDGE_COSINE;
            if (!flat) {
                AppendLine(geometry, vertices[edges[begin].low], vertices[edges[begin].high]);
            }
            begin = end;
        }
        return geometry;
    }
}
