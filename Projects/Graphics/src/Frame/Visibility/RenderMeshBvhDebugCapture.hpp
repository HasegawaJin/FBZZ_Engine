/// @file    RenderMeshBvhDebugCapture.hpp
/// @brief   空間索引の BVH 階層を、上限付きの診断値として取り出す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include "RenderMeshSpatialIndex.hpp"
#include "RenderMeshSpatialTypes.hpp"
#include <Graphics/RHI/Diagnostics/RenderBvhDebug.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace fbzz::renderer::spatial_detail {

/// @brief 空間索引への const 参照を持ち、BVH の節点と選択した入力の経路を診断用に写す。
/// @note 索引は変更しない。診断が無効な場合に木や節点状態を複製しない。
class RenderMeshBvhDebugCapture {
public:
    /// @param[in] index 診断対象の索引。この診断器の寿命の間は有効であること。
    explicit RenderMeshBvhDebugCapture(const RenderMeshSpatialIndex& index) : m_index(index) {}

    /// @note Hierarchy inspection is capped independently of filtered output; selected lookup has a separate fixed ordinal budget and never maintains an OFF identity map.
    /// @note The diagnostic vector alone is allocated, at the requested hard cap; neither tree nor per-node states are copied when capture is disabled.
    /// @param[in] request 取得する深さ・節点数の上限と選択対象。
    /// @param[out] capture 結果を書き込む診断値。
    /// @param[in] mode 呼び出し側の問い合わせ方式。LINEAR なら階層は取り出さない。
    void Capture(const RenderBvhDebugRequest& request, RenderBvhDebugSnapshot& capture, QueryMode mode) const
    {
        capture.nodes.clear();
        capture.truncated = capture.selectedFound = capture.selectedLookupTruncated = false;
        capture.examinedNodes = capture.selectionSourcesExamined = 0;
        capture.visitedNodes = capture.testedLeaves = capture.candidates = 0;
        capture.totalNodes = 0;
        capture.unboundedSources = m_index.Population().unboundedSources;
        capture.availability = mode == QueryMode::LINEAR ? RenderBvhDebugAvailability::LINEAR_MODE
            : RenderBvhDebugAvailability::NO_CURRENT_TREE;
        if (mode == QueryMode::LINEAR || !m_index.IsCurrent()) {
            return;
        }
        capture.availability = RenderBvhDebugAvailability::READY;
        capture.totalNodes = m_index.StaticTree().nodes.size() + m_index.DynamicTree().nodes.size();
        const uint32_t limit = (std::min)(request.maxNodes, RENDER_BVH_DEBUG_MAX_NODES);
        if (request.minDepth > request.maxDepth) {
            return;
        }
        if (limit == 0) {
            capture.selectedLookupTruncated = request.sourceIndex != RenderMeshSpatialIndex::NO_INDEX && !m_index.Entries().empty();
            capture.truncated = capture.totalNodes != 0 || capture.selectedLookupTruncated;
            return;
        }
        capture.nodes.reserve((std::min)(static_cast<size_t>(limit), static_cast<size_t>(capture.totalNodes)));
        if (!request.selectedOnly) {
            AppendTree(request, capture, limit, m_index.StaticTree(), RenderBvhDebugPartition::STATIC);
            AppendTree(request, capture, limit, m_index.DynamicTree(), RenderBvhDebugPartition::DYNAMIC);
        }
        if (request.sourceIndex == RenderMeshSpatialIndex::NO_INDEX) {
            return;
        }
        const size_t selectionLimit = (std::min)(m_index.Entries().size(), static_cast<size_t>(RENDER_BVH_DEBUG_MAX_SELECTION_SOURCES));
        for (size_t ordinal = 0; ordinal < selectionLimit; ++ordinal) {
            ++capture.selectionSourcesExamined;
            const auto& entry = m_index.Entries()[ordinal];
            if (entry.source.identity.index != request.sourceIndex || entry.source.identity.generation != request.sourceGeneration) {
                continue;
            }
            capture.selectedFound = true;
            if (!entry.bounded || entry.leaf == RenderMeshSpatialIndex::NO_INDEX) {
                continue;
            }
            const auto partition = entry.source.dynamic ? RenderBvhDebugPartition::DYNAMIC : RenderBvhDebugPartition::STATIC;
            const auto& tree = entry.source.dynamic ? m_index.DynamicTree() : m_index.StaticTree();
            if (request.selectedOnly) {
                AddPathToRoot(request, capture, limit, tree, partition, entry.leaf);
            } else {
                MarkCoveringNodes(capture, tree, partition, entry.leaf);
            }
        }
        capture.selectedLookupTruncated = selectionLimit < m_index.Entries().size();
        capture.truncated = capture.truncated || capture.selectedLookupTruncated;
    }

private:
    using Tree = RenderMeshSpatialIndex::Tree;

    static bool InDepthRange(const RenderBvhDebugRequest& request, uint32_t depth)
    {
        return depth >= request.minDepth && depth <= request.maxDepth;
    }

    /// @brief 1 本の木を前順で走査し、深さの範囲内の節点を上限 limit まで capture へ足す。上限に達したら truncated を立てて止める。
    void AppendTree(const RenderBvhDebugRequest& request, RenderBvhDebugSnapshot& capture, uint32_t limit,
        const Tree& tree, RenderBvhDebugPartition partition) const
    {
        for (uint32_t index = 0; index < tree.nodes.size();) {
            if (capture.examinedNodes == limit) {
                capture.truncated = true;
                return;
            }
            ++capture.examinedNodes;
            const uint32_t depth = NodeDepth(tree, index);
            if (InDepthRange(request, depth)) {
                if (capture.nodes.size() == limit) {
                    capture.truncated = true;
                    return;
                }
                capture.nodes.push_back(DebugNode(tree, partition, index));
            }
            index = depth >= request.maxDepth ? tree.nodes[index].escape : index + 1;
        }
    }

    /// @brief 選択した葉から根までの経路の節点を、まだ無いものだけ並び順を保って足し、selectedPath を立てる。
    void AddPathToRoot(const RenderBvhDebugRequest& request, RenderBvhDebugSnapshot& capture, uint32_t limit,
        const Tree& tree, RenderBvhDebugPartition partition, uint32_t leaf) const
    {
        for (uint32_t index = leaf; index != RenderMeshSpatialIndex::NO_INDEX; index = tree.nodes[index].parent) {
            if (capture.examinedNodes == limit) {
                capture.truncated = true;
                break;
            }
            ++capture.examinedNodes;
            if (!InDepthRange(request, NodeDepth(tree, index)) || CapturedNode(capture, partition, index)) {
                continue;
            }
            if (capture.nodes.size() == limit) {
                capture.truncated = true;
                continue;
            }
            auto node = DebugNode(tree, partition, index);
            node.selectedPath = true;
            capture.nodes.insert(std::lower_bound(capture.nodes.begin(), capture.nodes.end(), node, DebugNodeLess), node);
        }
    }

    /// @brief すでに取り出した節点のうち、選択した葉を含むもの (葉が節点の範囲に入るもの) に selectedPath を立てる。
    static void MarkCoveringNodes(RenderBvhDebugSnapshot& capture, const Tree& tree,
        RenderBvhDebugPartition partition, uint32_t leaf)
    {
        for (auto& node : capture.nodes) {
            if (node.partition == partition && leaf >= node.nodeIndex && leaf < tree.nodes[node.nodeIndex].escape) {
                node.selectedPath = true;
            }
        }
    }

    static bool DebugNodeLess(const RenderBvhDebugNode& a, const RenderBvhDebugNode& b)
    {
        return a.partition != b.partition ? a.partition < b.partition : a.nodeIndex < b.nodeIndex;
    }

    static RenderBvhDebugNode* CapturedNode(RenderBvhDebugSnapshot& capture,
        RenderBvhDebugPartition partition, uint32_t index)
    {
        RenderBvhDebugNode key;
        key.partition = partition;
        key.nodeIndex = index;
        const auto found = std::lower_bound(capture.nodes.begin(), capture.nodes.end(), key, DebugNodeLess);
        return found != capture.nodes.end() && found->partition == partition && found->nodeIndex == index ? &*found : nullptr;
    }

    static uint32_t NodeDepth(const Tree& tree, uint32_t index)
    {
        uint32_t depth = 0;
        for (uint32_t parent = tree.nodes[index].parent; parent != RenderMeshSpatialIndex::NO_INDEX; parent = tree.nodes[parent].parent) {
            ++depth;
        }
        return depth;
    }

    RenderBvhDebugNode DebugNode(const Tree& tree, RenderBvhDebugPartition partition, uint32_t index) const
    {
        const auto& node = tree.nodes[index];
        RenderBvhDebugNode value;
        value.low = node.bounds.low;
        value.high = node.bounds.high;
        value.nodeIndex = index;
        value.parentIndex = node.parent;
        value.depth = NodeDepth(tree, index);
        value.partition = partition;
        value.leaf = node.IsLeaf();
        if (value.leaf) {
            const auto& identity = m_index.Entries()[node.source].source.identity;
            value.sourceIndex = identity.index;
            value.sourceGeneration = identity.generation;
            value.skinned = identity.skinned;
        }
        return value;
    }


    const RenderMeshSpatialIndex& m_index; ///< 診断対象の索引。
};

} // namespace fbzz::renderer::spatial_detail
