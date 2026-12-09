/// @file    RenderMeshFrustumQuery.hpp
/// @brief   空間索引に対する視錐台の和集合の問い合わせ。候補の序数を入力順で返す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include "RenderMeshBvhDebugCapture.hpp"
#include "RenderMeshSpatialBounds.hpp"
#include "RenderMeshSpatialIndex.hpp"
#include "RenderMeshSpatialTypes.hpp"
#include <Graphics/RHI/Diagnostics/RenderBvhDebug.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace fbzz::renderer::spatial_detail {

/// @brief 空間索引への const 参照を持ち、視錐台の和集合に入りうる球の序数を集める。
/// @note 索引より長く生きてはならない。索引の Refresh と同じスレッドで呼ぶ。
/// @note 影・カメラ・反射面の候補収集がこの 1 つの問い合わせを共有する。
class RenderMeshFrustumQuery {
public:
    /// @param[in] index 問い合わせ対象の索引。呼び出し中だけでなく、この問い合わせの寿命の間は有効であること。
    explicit RenderMeshFrustumQuery(const RenderMeshSpatialIndex& index) : m_index(index) {}

    /// @note Each pointer names an independent query volume; nullptr means an unbounded volume and an empty span means no consumers.
    /// @note Unproven spheres and frusta remain candidates. The owning consumer applies its original exact leaf predicate afterwards.
    void QueryUnion(std::span<const math::Frustum* const> frusta, std::vector<uint32_t>& output,
        QueryDiagnostics& diagnostics, QueryMode mode = QueryMode::BVH,
        const RenderBvhDebugRequest* debugRequest = nullptr, RenderBvhDebugSnapshot* debugSnapshot = nullptr) const
    {
        output.clear();
        diagnostics = {};
        auto* capture = debugRequest && debugRequest->enabled && debugSnapshot
            && debugRequest->sceneGeneration == m_index.SceneGeneration() ? debugSnapshot : nullptr;
        if (capture) {
            RenderMeshBvhDebugCapture(m_index).Capture(*debugRequest, *capture, mode);
        }
        if (frusta.empty()) {
            if (capture) {
                capture->availability = RenderBvhDebugAvailability::NO_SHADOW_VOLUMES;
            }
            return;
        }
        for (const auto* frustum : frusta) {
            if (!frustum || !MeshBoundsMath::SafeFrustum(*frustum)) {
                diagnostics.numericFallback = frustum != nullptr;
                AppendAll(output);
                diagnostics.candidates = output.size();
                if (capture) {
                    capture->availability = RenderBvhDebugAvailability::NUMERIC_FALLBACK;
                    capture->candidates = diagnostics.candidates;
                }
                return;
            }
        }
        diagnostics.linear = mode == QueryMode::LINEAR || !m_index.IsCurrent();
        if (diagnostics.linear) {
            for (size_t index = 0; index < m_index.Entries().size(); ++index) {
                ++diagnostics.testedLeaves;
                const auto& entry = m_index.Entries()[index];
                if (!entry.bounded || MeshBoundsMath::SphereMatches(entry.source, frusta)) {
                    output.push_back(static_cast<uint32_t>(index));
                }
            }
        } else {
            QueryTree(m_index.StaticTree(), frusta, output, diagnostics, capture, RenderBvhDebugPartition::STATIC);
            QueryTree(m_index.DynamicTree(), frusta, output, diagnostics, capture, RenderBvhDebugPartition::DYNAMIC);
            for (uint32_t index : m_index.Unbounded()) {
                output.push_back(index);
            }
            std::sort(output.begin(), output.end());
        }
        diagnostics.candidates = output.size();
        if (capture) {
            capture->visitedNodes = diagnostics.visitedNodes;
            capture->testedLeaves = diagnostics.testedLeaves;
            capture->candidates = diagnostics.candidates;
        }
    }

private:
    using Tree = RenderMeshSpatialIndex::Tree;

    void AppendAll(std::vector<uint32_t>& output) const
    {
        output.reserve(m_index.Entries().size());
        for (size_t index = 0; index < m_index.Entries().size(); ++index) {
            output.push_back(static_cast<uint32_t>(index));
        }
    }

    void QueryTree(const Tree& tree, std::span<const math::Frustum* const> frusta,
        std::vector<uint32_t>& output, QueryDiagnostics& diagnostics, RenderBvhDebugSnapshot* capture,
        RenderBvhDebugPartition partition) const
    {
        if (frusta.size() > 1 && frusta.size() <= std::numeric_limits<uint64_t>::digits) {
            QueryTreeVolumes<true>(tree, frusta, output, diagnostics, capture, partition);
        }
        else {
            QueryTreeVolumes<false>(tree, frusta, output, diagnostics, capture, partition);
        }
    }

    /// @brief デバッグ取得用の節点列を、先行順の走査に合わせて前へだけ進める読み取り位置。
    /// @note 走査は index+1 か escape へ進むだけなので、記録済みの節点は高々 1 回だけ通り過ぎる。飛ばした子孫は UNOBSERVED のまま残る。
    struct NodeObserver {
        std::vector<RenderBvhDebugNode>* m_nodes;  ///< 取得先の節点列。nullptr なら取得しない。
        RenderBvhDebugPartition m_partition;  ///< 今走査している分割。
        size_t m_position = 0;  ///< 次に照合する記録の位置。

        /// @brief 今回の節点が記録の対象なら、その記録を返す。対象でなければ nullptr。
        RenderBvhDebugNode* Observe(uint32_t index)
        {
            if (!m_nodes) {
                return nullptr;
            }
            auto& nodes = *m_nodes;
            while (m_position < nodes.size() && (nodes[m_position].partition < m_partition
                || (nodes[m_position].partition == m_partition && nodes[m_position].nodeIndex < index))) {
                ++m_position;
            }
            if (m_position == nodes.size() || nodes[m_position].partition != m_partition) {
                m_nodes = nullptr;
                return nullptr;
            }
            if (nodes[m_position].nodeIndex != index) {
                return nullptr;
            }
            auto* observed = &nodes[m_position++];
            if (m_position == nodes.size() || nodes[m_position].partition != m_partition) {
                m_nodes = nullptr;
            }
            return observed;
        }
    };

    /// @brief 節点の境界が視錐台の和集合に入りうるかを調べる。MASKED のときは、子孫を除外できる視錐台を descendants から落とす。
    template<bool MASKED, class Node>
    static bool NodeMatches(const Node& node, std::span<const math::Frustum* const> frusta, uint64_t surviving,
        uint64_t& descendants)
    {
        if constexpr (MASKED) {
            for (uint64_t remaining = surviving; remaining != 0; remaining &= remaining - 1) {
                const auto volume = std::countr_zero(remaining);
                bool excludesDescendants = false;
                if (MeshBoundsMath::BoundsMatch(node.bounds, *frusta[volume], &excludesDescendants)) {
                    // Untested volumes remain active; preserve union short-circuiting when the first volume already accepts this node.
                    return true;
                }
                if (excludesDescendants) {
                    descendants &= ~(uint64_t{1} << volume);
                }
            }
            return false;
        } else {
            // Single volumes and larger unions keep the stackless full-volume method without mask work or fixed-width shifts.
            return MeshBoundsMath::BoundsMatchAny(node.bounds, frusta);
        }
    }

    /// @brief 葉の球が視錐台の和集合に入りうるか。MASKED のときは、まだ有効な視錐台 (descendants) だけで調べる。
    template<bool MASKED, class Node>
    bool LeafIsCandidate(const Node& node, std::span<const math::Frustum* const> frusta, uint64_t descendants) const
    {
        const auto& sphere = m_index.Entries()[node.source].source;
        if constexpr (MASKED) {
            return MeshBoundsMath::SphereMatches(sphere, frusta, descendants);
        } else {
            return MeshBoundsMath::SphereMatches(sphere, frusta);
        }
    }

    template<bool MASKED>
    void QueryTreeVolumes(const Tree& tree, std::span<const math::Frustum* const> frusta,
        std::vector<uint32_t>& output, QueryDiagnostics& diagnostics, RenderBvhDebugSnapshot* capture,
        RenderBvhDebugPartition partition) const
    {
        constexpr size_t MASK_BITS = std::numeric_limits<uint64_t>::digits;
        uint64_t surviving = 0;
        if constexpr (MASKED) {
            surviving = frusta.size() < MASK_BITS ? (uint64_t{1} << frusta.size()) - 1
                : std::numeric_limits<uint64_t>::max();
        }
        struct VolumeScope {
            uint64_t mask;   ///< 入る前に生き残っていた視錐台の集合。
            uint32_t escape; ///< この範囲が終わる節点の添字。
        };
        // Each nested scope removes at least one of at most 64 bits; scopes restore sibling volumes without node-sized scratch or heap allocation.
        std::array<VolumeScope, MASKED ? MASK_BITS : 0> scopes;
        size_t scopeCount = 0;
        NodeObserver observer{ capture && !capture->nodes.empty() ? &capture->nodes : nullptr, partition };
        for (uint32_t index = 0; index < tree.nodes.size();) {
            if constexpr (MASKED) {
                while (scopeCount != 0 && index >= scopes[scopeCount - 1].escape) {
                    surviving = scopes[--scopeCount].mask;
                }
            }
            const auto& node = tree.nodes[index];
            ++diagnostics.visitedNodes;
            RenderBvhDebugNode* observed = observer.Observe(index);
            if (observed) {
                observed->state = RenderBvhDebugState::VISITED;
            }
            uint64_t descendants = surviving;
            if (!NodeMatches<MASKED>(node, frusta, surviving, descendants)) {
                if (observed) {
                    observed->state = RenderBvhDebugState::REJECTED;
                }
                index = node.escape;
                continue;
            }
            if (node.IsLeaf()) {
                ++diagnostics.testedLeaves;
                const bool candidate = LeafIsCandidate<MASKED>(node, frusta, descendants);
                if (candidate) {
                    output.push_back(node.source);
                }
                if (observed) {
                    observed->state = candidate ? RenderBvhDebugState::CANDIDATE : RenderBvhDebugState::REJECTED;
                }
            } else if constexpr (MASKED) {
                if (descendants != surviving) {
                    assert(scopeCount < scopes.size());
                    scopes[scopeCount++] = {surviving, node.escape};
                    surviving = descendants;
                }
            }
            ++index;
        }
    }

    const RenderMeshSpatialIndex& m_index; ///< 問い合わせ対象の索引。
};

} // namespace fbzz::renderer::spatial_detail
