/// @file    ColliderQueryIndex.hpp
/// @brief   空間クエリ用にコライダー境界を束ねる平坦な BVH の保持と候補列挙。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <Physics/World/ColliderLifetime.hpp>
#include <cstddef>
#include <cstdint>
#include <atomic>
#include <vector>

namespace fbzz::physics {

/// @brief コライダー登録の並びに対応する問い合わせ用 BVH。World が同期後に更新し、WorldQuery が読む。
/// @note コライダーは外部所有で直接変更できる。境界が更新時点と一致しない問い合わせは全候補の走査へ戻す。
class ColliderQueryIndex {
public:
    /// @brief 前回の更新要求があれば、境界とノードを今のコライダー登録へ合わせる。
    /// @param[in] colliders 登録済みコライダーの並び。
    /// @param[in] lifetimes colliders と同じ添字で形状と剛体の寿命を検証する並び。
    void Refresh(const std::vector<ColliderInstance>& colliders, const std::vector<ColliderLifetime>& lifetimes);
    /// @brief ノードを捨てる。次の Refresh までは全候補の走査になる。
    void Invalidate() { m_nodes.clear(); }
    /// @brief 索引が今のコライダー境界と一致して使えるか。次の安全点での Refresh を要求する。
    /// @note 並行 read query から呼べる。
    [[nodiscard]] bool MatchesColliders(const std::vector<ColliderInstance>& colliders,
                                        const std::vector<ColliderLifetime>& lifetimes) const;

    /// @note 作業状態を書き換えず、visit 内の再入問い合わせと複数スレッドの読み取りを許す。
    /// @param[in] preparedIndex バッチ開始時の索引の有効性。nullptr の場合はこの問い合わせで照合する。
    template<typename Callback>
    void ForEachCandidate(const AABB& queryBounds, const std::vector<ColliderInstance>& colliders,
                          const std::vector<ColliderLifetime>& lifetimes, Callback&& visitCandidate,
                          const bool* preparedIndex = nullptr) const
    {
        const bool useIndex = preparedIndex ? *preparedIndex : MatchesColliders(colliders, lifetimes);
        if (useIndex) {
            for (size_t nodeIndex = 0; nodeIndex < m_nodes.size();) {
                const Node& node = m_nodes[nodeIndex];
                if (!node.bounds.Overlaps(queryBounds)) {
                    nodeIndex = node.nextAfterSubtree;
                    continue;
                }
                if (node.colliderIndex != SIZE_MAX) {
                    visitCandidate(node.colliderIndex, colliders[node.colliderIndex]);
                }
                ++nodeIndex;
            }
            return;
        }
        for (size_t colliderIndex = 0; colliderIndex < colliders.size(); ++colliderIndex) {
            if (lifetimes[colliderIndex].IsAlive(colliders[colliderIndex])) {
                visitCandidate(colliderIndex, colliders[colliderIndex]);
            }
        }
    }

private:
    struct Node {
        AABB bounds; ///< この部分木に含まれるコライダーを包むワールド AABB [m]。
        size_t colliderIndex = SIZE_MAX; ///< 葉が指すコライダー登録の添字。内部ノードでは SIZE_MAX。
        size_t nextAfterSubtree = 0; ///< この部分木を飛ばすときに進む m_nodes の添字。
    };
    enum class Update { UNAVAILABLE, REFIT, REBUILD };

    [[nodiscard]] Update CaptureInputs(const std::vector<ColliderInstance>& colliders,
                                       const std::vector<ColliderLifetime>& lifetimes);
    void RefitNodes();
    void RebuildNodes();
    size_t BuildNode(size_t rangeBegin, size_t rangeEnd);

    std::vector<Node> m_nodes; ///< 問い合わせ用 BVH のノード。親と左の子を順に格納する。
    std::vector<AABB> m_indexedBounds; ///< 索引を更新した時点のコライダー境界。添字はコライダー登録と同じ。
    std::vector<size_t> m_buildOrder; ///< BVH 構築で分割するコライダー登録の添字配列。
    std::vector<const Collider*> m_indexedIdentities; ///< 索引を更新した時点の比較用コライダー識別子。非所有。
    alignas(std::atomic_ref<bool>::required_alignment) mutable bool m_refreshRequested = false; ///< World の move を保ちつつ、並行 read query から次の安全点での refit 要求だけを記録する。
};

} /// @note namespace fbzz::physics
