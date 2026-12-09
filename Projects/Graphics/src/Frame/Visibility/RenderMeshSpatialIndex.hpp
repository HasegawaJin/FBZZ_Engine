/// @file    RenderMeshSpatialIndex.hpp
/// @brief   不変snapshotの球を照合し、静的・動的の独立BVHを所有して構築・更新する (問い合わせは別クラス)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include "../../RHI/Resources/DeferredDirtySet.hpp"
#include "RenderMeshSpatialBounds.hpp"
#include "RenderMeshSpatialTypes.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <vector>

namespace fbzz::renderer::spatial_detail {

/// @note Caller supplies all current sources in snapshot order; Refresh keeps the O(R) witness scan required by public direct-field writes.
/// @note Values only; no Scene/Component/resource pointer is retained. Callers serialize Refresh and Query on their owning thread.
/// @note A query returns owning ordinal values, never node references; a later Refresh cannot change an already returned candidate batch.
/// @note STABLE retains ordinal leaves across replacement/reorder only while count, boundedness and explicit dynamic class agree; every sphere is still witnessed.
/// @pre sources.size() <= UINT32_MAX / 2; snapshot object ordinals and flattened node offsets use uint32_t.
/// @note 問い合わせは RenderMeshFrustumQuery (視錐台の和集合) と RenderMeshBvhDebugCapture (診断) が const 参照で行う。この型は構築・更新と保持だけを持つ。
class RenderMeshSpatialIndex {
public:
    static constexpr uint32_t NO_INDEX = std::numeric_limits<uint32_t>::max(); ///< 無効な添字。

    /// @brief 入力 1 件ごとの保持値。
    struct Entry {
        MeshSource source;           ///< 現在の球。
        uint32_t leaf = NO_INDEX;    ///< 属する木の葉節点の添字。境界なしは NO_INDEX。
        bool bounded = false;        ///< 安全な有限球か。
    };

    /// @brief 前順で平坦化した BVH の節点。
    struct Node {
        MeshBounds bounds;           ///< 部分木を覆う境界箱。
        uint32_t escape = NO_INDEX;  ///< 部分木の次の節点の添字。
        uint32_t parent = NO_INDEX;  ///< 親節点の添字。
        uint32_t source = NO_INDEX;  ///< 葉の場合の入力序数。
        bool IsLeaf() const { return source != NO_INDEX; }
    };

    /// @brief 静的または動的 1 区画の BVH。
    struct Tree {
        std::vector<Node> nodes;            ///< 前順の節点列。
        std::vector<uint32_t> order;        ///< 構築時の入力序数の並び。
        std::vector<uint32_t> dirty;        ///< refit 対象の祖先節点。
        std::vector<uint64_t> dirtyStamps;  ///< 節点ごとの refit 印。
        uint64_t stamp = 0;                 ///< 現在の refit 印。
    };

    [[nodiscard]] UpdateDiagnostics Refresh(uint64_t sceneGeneration, std::span<const MeshSource> sources,
        const IndexOptions& options)
    {
        UpdateDiagnostics diagnostics;
        diagnostics.sources = sources.size();
        diagnostics.witnessedSources = sources.size();
        assert(sources.size() <= std::numeric_limits<uint32_t>::max() / 2);
        if (m_sceneGeneration != sceneGeneration) {
            m_sceneGeneration = sceneGeneration;
            m_entries.clear();
            m_static = {};
            m_dynamic = {};
            m_current = false;
            m_dirty.Reset(sceneGeneration);
        }
        bool topologyChanged = m_entries.size() != sources.size() || m_updateMode != options.updateMode;
        m_updateMode = options.updateMode;
        const size_t oldCount = m_entries.size();
        m_entries.resize(sources.size());
        for (size_t index = 0; index < sources.size(); ++index) {
            topologyChanged |= RefreshEntry(index, oldCount, sceneGeneration, sources[index], diagnostics);
        }
        if (oldCount > sources.size()) {
            diagnostics.changedMembership += oldCount - sources.size();
        }
        (void)m_dirty.TakePending(sceneGeneration, m_changes);
        const bool enoughItems = options.mode == QueryMode::BVH || sources.size() >= options.minimumTreeItems;
        const bool dense = IsDenseChange(diagnostics.changedBounds, sources.size(), options);
        const bool linear = options.mode == QueryMode::LINEAR || !enoughItems || sceneGeneration == 0;
        if (linear || (dense && !topologyChanged && options.denseUpdate == DenseUpdate::LINEAR)) {
            m_current = false;
            diagnostics.denseLinearFallback = !linear;
        } else if (!m_current || topologyChanged || (dense && options.denseUpdate == DenseUpdate::REBUILD)) {
            Rebuild(m_static, false);
            Rebuild(m_dynamic, true);
            diagnostics.rebuiltTrees = static_cast<size_t>(!m_static.nodes.empty()) + !m_dynamic.nodes.empty();
            m_current = true;
        } else if (!m_changes.empty()) {
            Refit(m_static, false, diagnostics);
            Refit(m_dynamic, true, diagnostics);
        }
        m_changes.clear();
        diagnostics.nodes = m_static.nodes.size() + m_dynamic.nodes.size();
        diagnostics.retainedBytes = RetainedBytes();
        m_options = options;
        m_population = diagnostics;
        return diagnostics;
    }

    /// @note Caller proves a complete ordinal journal from the immediately preceding geometry version; unknown/gapped lineage requires Refresh.
    /// @note Invalid ordinals, changed topology or a requested dense rebuild return false before mutating entry values; Refresh then witnesses all sources.
    [[nodiscard]] bool ApplyChanges(uint64_t sceneGeneration, std::span<const MeshSource> sources,
        std::span<const uint32_t> ordinals, const IndexOptions& options, UpdateDiagnostics& diagnostics)
    {
        if (options.updateMode != UpdateMode::STABLE || !SameOptions(m_options, options) || !m_current
            || sceneGeneration == 0 || m_sceneGeneration != sceneGeneration || sources.size() != m_entries.size()) {
            return false;
        }
        for (uint32_t ordinal : ordinals) {
            if (ordinal >= m_entries.size()) {
                return false;
            }
            const auto& entry = m_entries[ordinal];
            const auto& source = sources[ordinal];
            if (entry.bounded != MeshBoundsMath::SafeSphere(source) || entry.source.dynamic != source.dynamic
                || (entry.bounded && entry.leaf == NO_INDEX)) {
                return false;
            }
        }
        for (uint32_t ordinal : ordinals) {
            (void)m_dirty.Mark(sceneGeneration, ordinal, uint32_t{1});
        }
        (void)m_dirty.TakePending(sceneGeneration, m_changes);
        UpdateDiagnostics update;
        update.sources = sources.size();
        update.staticSources = m_population.staticSources;
        update.dynamicSources = m_population.dynamicSources;
        update.unboundedSources = m_population.unboundedSources;
        update.witnessedSources = m_changes.size();
        for (auto& change : m_changes) {
            const auto& entry = m_entries[change.key];
            const auto& source = sources[change.key];
            update.changedMembership += entry.source.identity != source.identity;
            change.reasons = MeshBoundsMath::SameSphere(entry.source, source) ? 0 : 1;
            update.changedBounds += change.reasons != 0;
        }
        const bool dense = IsDenseChange(update.changedBounds, sources.size(), options);
        if (dense && options.denseUpdate == DenseUpdate::REBUILD) {
            m_changes.clear();
            return false;
        }
        for (const auto& change : m_changes) {
            m_entries[change.key].source = sources[change.key];
        }
        if (dense && options.denseUpdate == DenseUpdate::LINEAR) {
            m_current = false;
            update.denseLinearFallback = true;
        } else if (update.changedBounds != 0) {
            Refit(m_static, false, update);
            Refit(m_dynamic, true, update);
        }
        m_changes.clear();
        update.nodes = m_static.nodes.size() + m_dynamic.nodes.size();
        update.retainedBytes = RetainedBytes();
        m_population = update;
        diagnostics = update;
        return true;
    }

    [[nodiscard]] size_t RetainedBytes() const
    {
        return m_entries.capacity() * sizeof(Entry) + m_unbounded.capacity() * sizeof(uint32_t)
            + TreeBytes(m_static) + TreeBytes(m_dynamic) + m_dirty.RetainedBytes()
            + m_changes.capacity() * sizeof(DirtySet::Entry);
    }

    /// @name 問い合わせ側が読む値 (読み取り専用)
    /// @{
    [[nodiscard]] uint64_t SceneGeneration() const { return m_sceneGeneration; }
    [[nodiscard]] bool IsCurrent() const { return m_current; }
    [[nodiscard]] const UpdateDiagnostics& Population() const { return m_population; }
    [[nodiscard]] std::span<const Entry> Entries() const { return m_entries; }
    [[nodiscard]] std::span<const uint32_t> Unbounded() const { return m_unbounded; }
    [[nodiscard]] const Tree& StaticTree() const { return m_static; }
    [[nodiscard]] const Tree& DynamicTree() const { return m_dynamic; }
    /// @}

private:
    /// @brief 入力 1 件ぶんの保持値を更新し、診断値へ数える。
    /// @return 木の構成が変わる (所有者の入れ替わり・有界性や動的の区分の変化) なら true。
    bool RefreshEntry(size_t index, size_t oldCount, uint64_t sceneGeneration, const MeshSource& source,
        UpdateDiagnostics& diagnostics)
    {
        const bool stable = m_updateMode == UpdateMode::STABLE;
        auto& entry = m_entries[index];
        const bool sameOwner = index < oldCount && entry.source.identity == source.identity;
        const bool bounded = MeshBoundsMath::SafeSphere(source);
        const bool sameSphere = index < oldCount && MeshBoundsMath::SameSphere(entry.source, source);
        const bool boundsChanged = !sameSphere || (!stable && !sameOwner);
        const bool dynamic = source.dynamic || (!stable && sameOwner && (entry.source.dynamic || boundsChanged));
        diagnostics.changedMembership += !sameOwner;
        diagnostics.changedBounds += boundsChanged;
        const bool topologyChanged = (!stable && !sameOwner) || entry.bounded != bounded || entry.source.dynamic != dynamic;
        entry.source = source;
        entry.source.dynamic = dynamic;
        entry.bounded = bounded;
        if (boundsChanged) {
            (void)m_dirty.Mark(sceneGeneration, index, uint32_t{1});
        }
        if (!bounded) {
            ++diagnostics.unboundedSources;
        } else if (dynamic) {
            ++diagnostics.dynamicSources;
        } else {
            ++diagnostics.staticSources;
        }
        return topologyChanged;
    }

    /// @brief 境界が変わった入力の割合が、密な更新とみなす閾値 (denseChangeRatio) を超えたか。
    static bool IsDenseChange(size_t changedBounds, size_t sourceCount, const IndexOptions& options)
    {
        const double ratio = sourceCount == 0 ? 0.0 : static_cast<double>(changedBounds) / sourceCount;
        return ratio > (std::max)(0.0, static_cast<double>(options.denseChangeRatio));
    }

    using DirtySet = DeferredDirtySet<size_t>;

    void Rebuild(Tree& tree, bool dynamic)
    {
        FBZZ_PROFILE_SCOPE("RenderMeshSpatial::Rebuild");
        tree.nodes.clear();
        tree.order.clear();
        tree.dirty.clear();
        tree.dirtyStamps.clear();
        if (!dynamic) {
            m_unbounded.clear();
        }
        for (size_t index = 0; index < m_entries.size(); ++index) {
            auto& entry = m_entries[index];
            if (!entry.bounded) {
                entry.leaf = NO_INDEX;
                if (!dynamic) {
                    m_unbounded.push_back(static_cast<uint32_t>(index));
                }
            } else if (entry.source.dynamic == dynamic) {
                tree.order.push_back(static_cast<uint32_t>(index));
            }
        }
        if (tree.order.empty()) {
            return;
        }
        tree.nodes.reserve(tree.order.size() * 2 - 1);
        (void)BuildNode(tree, 0, tree.order.size(), NO_INDEX);
        tree.dirtyStamps.resize(tree.nodes.size(), 0);
        tree.stamp = 0;
    }

    /// @see https://pbr-book.org/4ed/Primitives_and_Intersection_Acceleration/Bounding_Volume_Hierarchies EqualCounts splitting and flattened BVH layout.
    uint32_t BuildNode(Tree& tree, size_t begin, size_t end, uint32_t parent)
    {
        const uint32_t nodeIndex = static_cast<uint32_t>(tree.nodes.size());
        tree.nodes.emplace_back();
        tree.nodes[nodeIndex].parent = parent;
        if (end - begin == 1) {
            const uint32_t source = tree.order[begin];
            tree.nodes[nodeIndex].source = source;
            tree.nodes[nodeIndex].bounds = MeshBoundsMath::SphereBounds(m_entries[source].source);
            m_entries[source].leaf = nodeIndex;
        } else {
            const bool stable = m_updateMode == UpdateMode::STABLE;
            const auto& first = m_entries[tree.order[begin]].source;
            MeshBounds bounds = stable ? MeshBounds{first.center, first.center} : MeshBoundsMath::SphereBounds(first);
            for (size_t index = begin + 1; index < end; ++index) {
                const auto& source = m_entries[tree.order[index]].source;
                bounds = MeshBoundsMath::Merge(bounds, stable ? MeshBounds{source.center, source.center} : MeshBoundsMath::SphereBounds(source));
            }
            const auto extent = bounds.high - bounds.low;
            const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
            const auto coordinate = [this, axis](uint32_t index) {
                const auto& center = m_entries[index].source.center;
                return axis == 0 ? center.x : (axis == 1 ? center.y : center.z);
            };
            const size_t middle = begin + (end - begin) / 2;
            std::nth_element(tree.order.begin() + begin, tree.order.begin() + middle, tree.order.begin() + end,
                [&coordinate](uint32_t a, uint32_t b) {
                    const float ca = coordinate(a), cb = coordinate(b);
                    return ca < cb || (ca == cb && a < b);
                });
            const uint32_t left = BuildNode(tree, begin, middle, nodeIndex);
            const uint32_t right = BuildNode(tree, middle, end, nodeIndex);
            // Stable splitting uses centroid extent; leaf AABBs are rounded once and merged bottom-up without extra retained scratch.
            tree.nodes[nodeIndex].bounds = stable ? MeshBoundsMath::Merge(tree.nodes[left].bounds, tree.nodes[right].bounds) : bounds;
        }
        tree.nodes[nodeIndex].escape = static_cast<uint32_t>(tree.nodes.size());
        return nodeIndex;
    }

    void Refit(Tree& tree, bool dynamic, UpdateDiagnostics& diagnostics)
    {
        if (tree.nodes.empty()) {
            return;
        }
        FBZZ_PROFILE_SCOPE("RenderMeshSpatial::Refit");
        tree.dirty.clear();
        if (++tree.stamp == 0) {
            std::fill(tree.dirtyStamps.begin(), tree.dirtyStamps.end(), 0);
            ++tree.stamp;
        }
        size_t leafCount = 0;
        for (const auto& change : m_changes) {
            if (change.reasons == 0 || change.key >= m_entries.size()) {
                continue;
            }
            const auto& entry = m_entries[change.key];
            if (!entry.bounded || entry.source.dynamic != dynamic || entry.leaf == NO_INDEX) {
                continue;
            }
            auto& leaf = tree.nodes[entry.leaf];
            leaf.bounds = MeshBoundsMath::SphereBounds(entry.source);
            ++leafCount;
            for (uint32_t parent = leaf.parent; parent != NO_INDEX; parent = tree.nodes[parent].parent) {
                if (tree.dirtyStamps[parent] == tree.stamp) {
                    break;
                }
                tree.dirtyStamps[parent] = tree.stamp;
                tree.dirty.push_back(parent);
            }
        }
        if (leafCount == 0) {
            return;
        }
        const auto refitNode = [&tree](uint32_t index) {
            auto& node = tree.nodes[index];
            const auto& left = tree.nodes[index + 1];
            node.bounds = MeshBoundsMath::Merge(left.bounds, tree.nodes[left.escape].bounds);
        };
        if (m_updateMode == UpdateMode::STABLE && tree.dirty.size() > tree.nodes.size() / 4) {
            // Preorder storage puts every child after its parent; reverse scanning preserves refit order and bounds dense work by the node count.
            for (size_t index = tree.nodes.size(); index-- > 0;) {
                if (tree.dirtyStamps[index] == tree.stamp) {
                    refitNode(static_cast<uint32_t>(index));
                }
            }
            diagnostics.refitScannedNodes += tree.nodes.size();
        } else {
            std::sort(tree.dirty.begin(), tree.dirty.end(), std::greater<uint32_t>{});
            for (uint32_t index : tree.dirty) {
                refitNode(index);
            }
            diagnostics.refitSortedAncestors += tree.dirty.size();
        }
        ++diagnostics.refittedTrees;
        diagnostics.refittedLeaves += leafCount;
    }

    static size_t TreeBytes(const Tree& tree)
    {
        return tree.nodes.capacity() * sizeof(Node) + (tree.order.capacity() + tree.dirty.capacity()) * sizeof(uint32_t)
            + tree.dirtyStamps.capacity() * sizeof(uint64_t);
    }

    uint64_t m_sceneGeneration = 0;                  ///< 現在のシーン世代。
    UpdateMode m_updateMode = UpdateMode::LEGACY;    ///< 直前の更新方式。
    IndexOptions m_options;                          ///< 直前の設定。
    UpdateDiagnostics m_population;                  ///< 直前の更新の診断値。
    bool m_current = false;                          ///< 木が現在値に一致しているか。
    std::vector<Entry> m_entries;                    ///< 入力順の保持値。
    std::vector<uint32_t> m_unbounded;               ///< 境界なしの入力序数。
    Tree m_static;                                   ///< 静的区画の木。
    Tree m_dynamic;                                  ///< 動的区画の木。
    DirtySet m_dirty;                                ///< 差分の集約。
    std::vector<DirtySet::Entry> m_changes;          ///< 今回の更新で処理する差分。
};

} // namespace fbzz::renderer::spatial_detail
