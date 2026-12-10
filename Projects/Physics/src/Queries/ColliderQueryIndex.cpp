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

/// これより少ないコライダーでは、索引を作る手間のほうが総当たりより重いので、索引を使わない。
constexpr size_t MIN_INDEXED_COLLIDERS = 16;

bool BoundsMatchExactly(const AABB& indexedBounds, const AABB& currentBounds)
{
    // 保存しておいた境界と、いまのコライダーの境界がビットまで同じかを調べる。コライダーは外部が直接動かせるので、更新後に動いていれば一致しない。
    // 許容誤差を付けないのは、少しでも動いた物が箱から漏れて、候補から落ちる (クエリが当たりを見逃す) ことを避けるため。
    return indexedBounds.min.x == currentBounds.min.x
        && indexedBounds.min.y == currentBounds.min.y
        && indexedBounds.min.z == currentBounds.min.z
        && indexedBounds.max.x == currentBounds.max.x
        && indexedBounds.max.y == currentBounds.max.y
        && indexedBounds.max.z == currentBounds.max.z;
}

} // namespace

void ColliderQueryIndex::Refresh(const std::vector<ColliderInstance>& colliders,
                                 const std::vector<ColliderLifetime>& lifetimes)
{
    // このファイルの全体像: 空間クエリ (レイキャスト・スフィアキャストなど) が、全コライダーを総当たりせず済むよう、コライダーの AABB (軸に平行な箱) を
    // 二分木 (BVH: 箱を箱で包んだ階層) にまとめた索引を作り、保つ。
    // スレッドの関係: 更新 (Refresh / Invalidate) はワールドの更新スレッド (物理を進める側) が、クエリを実行していない「安全点」でだけ行う。
    // 読み取り (MatchesColliders / ForEachCandidate) は複数のスレッドが同時に呼べる。読み取りが触るのは m_nodes などを「読む」ことと、更新要求の印 (atomic_ref) への書き込みだけ。
    // 用語: データ競合は、複数スレッドが同期なしに同じメモリを触り、1 つ以上が書くこと。読み取り同士はデータ競合にならないので、更新を安全点に限れば、読み取り側にロックは要らない。
    // 索引を最新のコライダーへ合わせる。呼ばれるスレッド: ワールドの更新スレッド (物理ステップ後・シーン同期後の安全点)。クエリが並行して走っていない時だけ呼ぶ。
    // 共有するもの: m_nodes・m_indexedBounds などの索引本体 (ここで書き換える) と、更新要求の印 m_refreshRequested (読み取り側のクエリが立てる)。
    // 要求の印が立っていなければ何もしないので、クエリを使わないワールドでは、毎ステップの走査コストはかからない。
    // コライダーが 0 件なら、索引も空にして終わる。要求の印は触らない。
    if (colliders.empty()) {
        m_nodes.clear();
        m_indexedBounds.clear();
        m_buildOrder.clear();
        m_indexedIdentities.clear();
        return;
    }
    // query を使わない World と substep に索引維持の走査を追加しない。
    // 「クエリが索引の古さに気付いた」という印を読んで、同時に false へ戻す (exchange は読みと書きを不可分に行う)。false だった (誰も要求していない) なら、更新せず戻る。
    // 印は C++20 の std::atomic_ref で包んでいる。普通の bool のメンバーなので、ワールドのムーブを保ちながら、必要なときだけ atomic として扱える。
    // relaxed にしている理由: この印は「更新が要るか」の合図だけで、索引の中身の可視性は担わない。クエリ側の store と、ここの exchange の間に、クエリの完了を待つ同期 (タスクの完了待ちなど) が入るので、印の順序づけには頼らない。
    // @see https://en.cppreference.com/w/cpp/atomic/atomic_ref std::atomic_ref
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    if (!std::atomic_ref<bool>(m_refreshRequested).exchange(false, std::memory_order_relaxed)) {
        return;
    }

    // 境界を取り込み、結果で 3 通りに分ける: 索引を使えない (UNAVAILABLE)、木の形はそのまま箱だけ更新 (REFIT)、木を作り直す (REBUILD)。
    switch (CaptureInputs(colliders, lifetimes)) {
    // 索引が使えない: ノードを空にする。以降のクエリは全候補の総当たりへ戻る (結果は正しく、遅いだけ)。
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
    // 今のコライダーの AABB を m_indexedBounds へ写し取り、木を作り直すか、箱だけ更新するかを決める。呼ばれるスレッド: Refresh と同じ (更新スレッド)。
    // canRefit は「同じコライダーが同じ並びで登録されている」ときだけ true。登録の増減や入れ替えがあると、木の葉の対応が崩れるので作り直す。
    const size_t colliderCount = colliders.size();
    bool canRefit = !m_nodes.empty() && m_indexedIdentities.size() == colliderCount;
    bool allBoundsUsable = true;

    // コライダーの数に合わせる。添字はコライダー登録の並びと同じにして、葉から境界を直接引けるようにする。
    m_indexedBounds.resize(colliderCount);
    for (size_t colliderIndex = 0; colliderIndex < colliderCount; ++colliderIndex) {
        const Collider* collider = colliders[colliderIndex].collider;
        canRefit &= colliderIndex < m_indexedIdentities.size()
            && m_indexedIdentities[colliderIndex] == collider;
        // 寿命が尽きた (形状や剛体が解放された) コライダーの境界は読まない。解放済みのメモリに触れないため。この場合は索引全体を使えないものとして扱う。
        if (!lifetimes[colliderIndex].IsAlive(colliders[colliderIndex])) {
            allBoundsUsable = false;
            continue;
        }
        AABB& indexedBounds = m_indexedBounds[colliderIndex];
        indexedBounds = collider->GetAABB();
        // NaN や無限大の境界が 1 つでもあると、箱の比較が成り立たず木が壊れるので、索引を諦める。
        allBoundsUsable &= HasFiniteQueryBounds(indexedBounds);
    }

    // どのコライダーを索引に入れたかの記録を更新する。次回、同じ並びかを比べて、REFIT できるかの判定に使う。ポインターは比較だけに使い、参照しない (非所有)。
    m_indexedIdentities.resize(colliderCount);
    for (size_t colliderIndex = 0; colliderIndex < colliderCount; ++colliderIndex) {
        m_indexedIdentities[colliderIndex] = colliders[colliderIndex].collider;
    }

    // 少数の形状や不正な境界では、索引構築の負担と保守的判定の欠落を避ける。
    // 少数のコライダーや使えない境界では、索引を作らないほうが速く、取りこぼしも出ない。
    if (!allBoundsUsable || colliderCount < MIN_INDEXED_COLLIDERS) {
        return Update::UNAVAILABLE;
    }
    return canRefit ? Update::REFIT : Update::REBUILD;
}

bool ColliderQueryIndex::MatchesColliders(const std::vector<ColliderInstance>& colliders,
                                          const std::vector<ColliderLifetime>& lifetimes) const
{
    // 索引がいまのコライダーの境界と一致していて使えるかを返す。呼ばれるスレッド: 複数のクエリスレッドが同時に呼びうる (const で、索引本体は読むだけ)。
    // 副作用として「更新が要る」印を立てる。印が立つと、次の安全点で更新スレッドの Refresh が索引を最新にする。クエリ中に索引を直接直さないのは、他のクエリスレッドが読んでいる最中に書くとデータ競合になるため。
    // 複数のクエリスレッドが同時に true を書いても、同じ値なので結果は変わらない。atomic_ref を使えば、この同時書き込みがデータ競合にならない。順序は relaxed で足りる (上の Refresh の説明を参照)。
    std::atomic_ref<bool>(m_refreshRequested).store(true, std::memory_order_relaxed);
    if (m_nodes.empty() || m_indexedBounds.size() != colliders.size()) {
        return false;
    }
    // 全コライダーについて、生きていて、境界が保存値と完全に同じことを確かめる。1 つでも違えば、この問い合わせは索引を使わず総当たりにする (索引は古いかもしれない)。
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
    // 木をゼロから作る。呼ばれるスレッド: 更新スレッド (安全点)。
    // m_buildOrder に 0..N-1 を入れて、これを BuildNode が分割の度に並べ替える。N 個の葉の二分木のノード数は 2N − 1 なので、先に確保して、構築中の再確保を避ける。
    const size_t colliderCount = m_indexedBounds.size();
    m_buildOrder.resize(colliderCount);
    std::iota(m_buildOrder.begin(), m_buildOrder.end(), size_t{0});
    m_nodes.clear();
    m_nodes.reserve(colliderCount * 2 - 1);
    BuildNode(0, colliderCount);
}

void ColliderQueryIndex::RefitNodes()
{
    // 木の形を変えず、各ノードの箱だけを最新の境界で更新する (Refit)。作り直しより安く、コライダーが少し動いただけのときに使う。呼ばれるスレッド: 更新スレッド。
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
    // [rangeBegin, rangeEnd) の葉をまとめるノードを作り、そのノードの添字を返す (再帰)。呼ばれるスレッド: 更新スレッド。
    // ノードは「親 → 左の子の部分木全体 → 右の子の部分木全体」の順に平坦な配列へ並ぶ (深さ優先)。nextAfterSubtree は「この部分木を丸ごと飛ばした次の添字」で、クエリが箱に当たらなかった枝を飛ばすのに使う。
    const size_t nodeIndex = m_nodes.size();
    m_nodes.emplace_back();

    // このノードが担当する葉すべてを包む箱を作る。
    AABB nodeBounds = m_indexedBounds[m_buildOrder[rangeBegin]];
    for (size_t orderIndex = rangeBegin + 1; orderIndex < rangeEnd; ++orderIndex) {
        nodeBounds = nodeBounds.Merge(m_indexedBounds[m_buildOrder[orderIndex]]);
    }
    m_nodes[nodeIndex].bounds = nodeBounds;

    // 葉が 1 つなら、そのコライダーを指して終わり。2 つ以上なら、中央値で 2 つに分けて、それぞれ再帰する。
    const size_t leafCount = rangeEnd - rangeBegin;
    if (leafCount == 1) {
        m_nodes[nodeIndex].colliderIndex = m_buildOrder[rangeBegin];
    } else {
        const math::Vector3 extent = nodeBounds.max - nodeBounds.min;
        // 最長軸の中心座標で二分する。同じ幅なら X、Y、Z の順に採る。
        // どの軸で分けるか: 箱がもっとも長い軸。長い方向で切ると、子の箱が細長くなりにくく、クエリが枝を飛ばしやすい。
        int splitAxis = 2;
        const bool xIsLongest = extent.x >= extent.y && extent.x >= extent.z;
        if (xIsLongest) {
            splitAxis = 0;
        } else if (extent.y >= extent.z) {
            splitAxis = 1;
        }
        // 分割軸方向の箱の中心座標。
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
        // 葉を中央値で 2 等分する (PBRT の EqualCounts)。葉の数が均等なので木が偏らず、深さが対数になる。
        const size_t medianIndex = rangeBegin + leafCount / 2;
        const auto buildOrder = m_buildOrder.begin();
        std::nth_element(buildOrder + rangeBegin, buildOrder + medianIndex, buildOrder + rangeEnd,
            [&centerAlongSplitAxis](size_t leftColliderIndex, size_t rightColliderIndex) {
            // 中央値の位置に正しい要素が来て、左が小さく右が大きくなるよう部分的に並べ替える。全体を整列するより速い (平均で線形)。比較が同値のときは登録順で決めて、同じ入力なら必ず同じ木になるようにする。
                const float leftCenter = centerAlongSplitAxis(leftColliderIndex);
                const float rightCenter = centerAlongSplitAxis(rightColliderIndex);
                return leftCenter < rightCenter
                    || (leftCenter == rightCenter && leftColliderIndex < rightColliderIndex);
            });
        BuildNode(rangeBegin, medianIndex);
        BuildNode(medianIndex, rangeEnd);
    }

    // 子の構築が終わったので、いま配列の末尾 = この部分木の次の位置。
    m_nodes[nodeIndex].nextAfterSubtree = m_nodes.size();
    return nodeIndex;
}

} // namespace fbzz::physics
