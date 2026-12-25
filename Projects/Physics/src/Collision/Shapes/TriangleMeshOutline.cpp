/// @file    TriangleMeshOutline.cpp
/// @brief   三角形メッシュの形の輪郭になる稜線を選び出す。
/// @author  Hasegawa Jin
/// @date    2026-12-23

#include <Physics/Collision/Shapes/TriangleMeshCollider.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <unordered_map>

namespace fbzz::physics
{
    namespace
    {
        constexpr float OUTLINE_ANGLE_COSINE = 0.94f; ///< 隣り合う面の法線の内積がこれより小さい辺を、形の角とみなす (およそ 20 度)。
        constexpr float OPEN_EDGE_STRENGTH = 2.0f; ///< 片側にしか面の無い辺の目立ちやすさ。真逆に折り返した角と同じ最大値。

        using PositionKey = std::array<uint32_t, 3>;

        struct PositionKeyHash
        {
            std::size_t operator()(const PositionKey& key) const
            {
                std::size_t hash = 1469598103934665603ull;
                for (const uint32_t part : key) {
                    hash = (hash ^ part) * 1099511628211ull;
                }
                return hash;
            }
        };

        /// @brief 0 と -0 を同じ位置として扱う、座標のビット列。
        PositionKey MakePositionKey(const math::Vector3& position)
        {
            return {std::bit_cast<uint32_t>(position.x + 0.0f), std::bit_cast<uint32_t>(position.y + 0.0f),
                    std::bit_cast<uint32_t>(position.z + 0.0f)};
        }

        struct SharedEdge
        {
            uint64_t key = 0; ///< 両端の位置の番号を、小さい方から詰めた値。同じ辺なら面によらず一致する。
            MeshOutlineEdge edge; ///< この辺を持つ三角形と角。
        };

        struct RankedEdge
        {
            float strength = 0.0f; ///< 折れ曲がりの大きさと長さの積。大きいほど形をよく表す。
            MeshOutlineEdge edge; ///< 輪郭に選んだ辺。
        };
    }

    void TriangleMeshCollider::PrepareOutlineEdges()
    {
        if (m_outlinePrepared) {
            return;
        }
        m_outlinePrepared = true;
        ++m_shapeRevision;
        m_outlineEdges.clear();

        // 法線や UV の継ぎ目で頂点が分かれていても隣の面を見つけられるよう、添字ではなく位置で辺を対応付ける。
        std::unordered_map<PositionKey, uint32_t, PositionKeyHash> positionIds;
        positionIds.reserve(m_bvh.triangles.size());
        std::vector<SharedEdge> edges;
        edges.reserve(m_bvh.triangles.size() * 3);
        for (std::size_t index = 0; index < m_bvh.triangles.size(); ++index)
        {
            const Triangle& triangle = m_bvh.triangles[index];
            uint32_t ids[3] = {};
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const auto [entry, inserted] = positionIds.try_emplace(MakePositionKey(triangle.v[corner]),
                    static_cast<uint32_t>(positionIds.size()));
                (void)inserted;
                ids[corner] = entry->second;
            }
            for (uint32_t corner = 0; corner < 3; ++corner) {
                const uint32_t start = ids[corner];
                const uint32_t end = ids[(corner + 1) % 3];
                const uint64_t key = (static_cast<uint64_t>(std::min(start, end)) << 32) | std::max(start, end);
                edges.push_back({key, {static_cast<uint32_t>(index), corner}});
            }
        }
        std::sort(edges.begin(), edges.end(), [](const SharedEdge& a, const SharedEdge& b) { return a.key < b.key; });

        std::vector<RankedEdge> ranked;
        for (std::size_t begin = 0; begin < edges.size();)
        {
            std::size_t end = begin + 1;
            while (end < edges.size() && edges[end].key == edges[begin].key) {
                ++end;
            }
            const Triangle& first = m_bvh.triangles[edges[begin].edge.triangle];
            float bend = end - begin == 1 ? OPEN_EDGE_STRENGTH : 0.0f;
            for (std::size_t other = begin + 1; other < end; ++other) {
                const float alignment = math::Vector3::Dot(first.normal, m_bvh.triangles[edges[other].edge.triangle].normal);
                bend = std::max(bend, alignment < OUTLINE_ANGLE_COSINE ? 1.0f - alignment : 0.0f);
            }
            if (bend > 0.0f) {
                const MeshOutlineEdge& edge = edges[begin].edge;
                const float length = (first.v[(edge.corner + 1) % 3] - first.v[edge.corner]).Length();
                ranked.push_back({bend * length, edge});
            }
            begin = end;
        }
        std::sort(ranked.begin(), ranked.end(), [](const RankedEdge& a, const RankedEdge& b) { return a.strength > b.strength; });

        m_outlineEdges.reserve(ranked.size());
        for (const RankedEdge& entry : ranked) {
            m_outlineEdges.push_back(entry.edge);
        }
    }
}
