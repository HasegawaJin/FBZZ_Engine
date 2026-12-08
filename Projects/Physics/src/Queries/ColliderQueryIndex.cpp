/// @file    ColliderQueryIndex.cpp
/// @brief   コライダー境界の取り込み・整合性確認と、クエリ用の平坦な BVH の構築・境界更新。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include <Physics/World/ColliderQueryIndex.hpp>
#include "WorldQueryGeometry.hpp"
#include <algorithm>
#include <atomic>
#include <numeric>

namespace fbzz::physics {

namespace {

using world_query_detail::HasFiniteQueryBounds;

constexpr size_t MIN_INDEXED_COLLIDERS = 16;

bool BoundsMatchExactly(const AABB& indexedBounds, const AABB& currentBounds)
{
    return indexedBounds.min.x == currentBounds.min.x
        && indexedBounds.min.y == currentBounds.min.y
        && indexedBounds.min.z == currentBounds.min.z
        && indexedBounds.max.x == currentBounds.max.x
        && indexedBounds.max.y == currentBounds.max.y
        && indexedBounds.max.z == currentBounds.max.z;
}

} /// @note namespace

void ColliderQueryIndex::Refresh(const std::vector<ColliderInstance>& colliders,
                                 const std::vector<ColliderLifetime>& lifetimes)
{
    if (colliders.empty()) {
        m_nodes.clear();
        m_indexedBounds.clear();
        m_buildOrder.clear();
        m_indexedIdentities.clear();
        return;
    }
    // query を使わない World と substep に索引維持の走査を追加しない。
    if (!std::atomic_ref<bool>(m_refreshRequested).exchange(false, std::memory_order_relaxed)) {
        return;
    }

    switch (CaptureInputs(colliders, lifetimes)) {
    case Update::UNAVAILABLE:
        m_nodes.clear();
        break;
    case Update::REFIT:
        RefitNodes();
        break;
    case Update::REBUILD:
        RebuildNodes();
        break;
    }
}

ColliderQueryIndex::Update ColliderQueryIndex::CaptureInputs(const std::vector<ColliderInstance>& colliders,
                                                             const std::vector<ColliderLifetime>& lifetimes)
{
    const size_t colliderCount = colliders.size();
    bool canRefit = !m_nodes.empty() && m_indexedIdentities.size() == colliderCount;
    bool allBoundsUsable = true;

    m_indexedBounds.resize(colliderCount);
    for (size_t colliderIndex = 0; colliderIndex < colliderCount; ++colliderIndex) {
        const Collider* collider = colliders[colliderIndex].collider;
        canRefit &= colliderIndex < m_indexedIdentities.size()
            && m_indexedIdentities[colliderIndex] == collider;
        if (!lifetimes[colliderIndex].IsAlive(colliders[colliderIndex])) {
            allBoundsUsable = false;
            continue;
        }
        AABB& indexedBounds = m_indexedBounds[colliderIndex];
        indexedBounds = collider->GetAABB();
        allBoundsUsable &= HasFiniteQueryBounds(indexedBounds);
    }

    m_indexedIdentities.resize(colliderCount);
    for (size_t colliderIndex = 0; colliderIndex < colliderCount; ++colliderIndex) {
        m_indexedIdentities[colliderIndex] = colliders[colliderIndex].collider;
    }

    // 少数の形状や不正な境界では、索引構築の負担と保守的判定の欠落を避ける。
    if (!allBoundsUsable || colliderCount < MIN_INDEXED_COLLIDERS) {
        return Update::UNAVAILABLE;
    }
    return canRefit ? Update::REFIT : Update::REBUILD;
}

bool ColliderQueryIndex::MatchesColliders(const std::vector<ColliderInstance>& colliders,
                                          const std::vector<ColliderLifetime>& lifetimes) const
{
    std::atomic_ref<bool>(m_refreshRequested).store(true, std::memory_order_relaxed);
    if (m_nodes.empty() || m_indexedBounds.size() != colliders.size()) {
        return false;
    }
    for (size_t colliderIndex = 0; colliderIndex < colliders.size(); ++colliderIndex) {
        if (!lifetimes[colliderIndex].IsAlive(colliders[colliderIndex])
            || !BoundsMatchExactly(m_indexedBounds[colliderIndex], colliders[colliderIndex].collider->GetAABB())) {
            return false;
        }
    }
    return true;
}

void ColliderQueryIndex::RebuildNodes()
{
    const size_t colliderCount = m_indexedBounds.size();
    m_buildOrder.resize(colliderCount);
    std::iota(m_buildOrder.begin(), m_buildOrder.end(), size_t{0});
    m_nodes.clear();
    m_nodes.reserve(colliderCount * 2 - 1);
    BuildNode(0, colliderCount);
}

void ColliderQueryIndex::RefitNodes()
{
    // 親が子より先に並ぶため、逆順なら更新済みの子の境界を使える。
    for (size_t remainingNodes = m_nodes.size(); remainingNodes > 0; --remainingNodes) {
        const size_t nodeIndex = remainingNodes - 1;
        Node& node = m_nodes[nodeIndex];
        if (node.colliderIndex != SIZE_MAX) {
            node.bounds = m_indexedBounds[node.colliderIndex];
            continue;
        }

        const Node& leftChild = m_nodes[nodeIndex + 1];
        const Node& rightChild = m_nodes[leftChild.nextAfterSubtree];
        node.bounds = leftChild.bounds.Merge(rightChild.bounds);
    }
}

/// @see https://pbr-book.org/4ed/Primitives_and_Intersection_Acceleration/Bounding_Volume_Hierarchies PBRT 7.3.1: EqualCounts の分割と flat BVH。
size_t ColliderQueryIndex::BuildNode(size_t rangeBegin, size_t rangeEnd)
{
    const size_t nodeIndex = m_nodes.size();
    m_nodes.emplace_back();

    AABB nodeBounds = m_indexedBounds[m_buildOrder[rangeBegin]];
    for (size_t orderIndex = rangeBegin + 1; orderIndex < rangeEnd; ++orderIndex) {
        nodeBounds = nodeBounds.Merge(m_indexedBounds[m_buildOrder[orderIndex]]);
    }
    m_nodes[nodeIndex].bounds = nodeBounds;

    const size_t leafCount = rangeEnd - rangeBegin;
    if (leafCount == 1) {
        m_nodes[nodeIndex].colliderIndex = m_buildOrder[rangeBegin];
    } else {
        const math::Vector3 extent = nodeBounds.max - nodeBounds.min;
        // 最長軸の中心座標で二分する。同じ幅なら X、Y、Z の順に採る。
        int splitAxis = 2;
        const bool xIsLongest = extent.x >= extent.y && extent.x >= extent.z;
        if (xIsLongest) {
            splitAxis = 0;
        } else if (extent.y >= extent.z) {
            splitAxis = 1;
        }
        const auto centerAlongSplitAxis = [this, splitAxis](size_t colliderIndex) {
            const AABB& bounds = m_indexedBounds[colliderIndex];
            // 加算前に半分にして、同符号の大きな境界値でも中心座標のオーバーフローを避ける。
            if (splitAxis == 0) {
                return bounds.min.x * 0.5f + bounds.max.x * 0.5f;
            }
            if (splitAxis == 1) {
                return bounds.min.y * 0.5f + bounds.max.y * 0.5f;
            }
            return bounds.min.z * 0.5f + bounds.max.z * 0.5f;
        };

        // 同じ中心座標でも登録順で並べ、再構築時の分割を揃える。
        const size_t medianIndex = rangeBegin + leafCount / 2;
        const auto buildOrder = m_buildOrder.begin();
        std::nth_element(buildOrder + rangeBegin, buildOrder + medianIndex, buildOrder + rangeEnd,
            [&centerAlongSplitAxis](size_t leftColliderIndex, size_t rightColliderIndex) {
                const float leftCenter = centerAlongSplitAxis(leftColliderIndex);
                const float rightCenter = centerAlongSplitAxis(rightColliderIndex);
                return leftCenter < rightCenter
                    || (leftCenter == rightCenter && leftColliderIndex < rightColliderIndex);
            });
        BuildNode(rangeBegin, medianIndex);
        BuildNode(medianIndex, rangeEnd);
    }

    m_nodes[nodeIndex].nextAfterSubtree = m_nodes.size();
    return nodeIndex;
}

} /// @note namespace fbzz::physics
