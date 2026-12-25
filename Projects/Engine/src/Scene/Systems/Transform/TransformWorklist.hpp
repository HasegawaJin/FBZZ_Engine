/// @file    TransformWorklist.hpp
/// @brief   子リンクを列挙せず、親を先に処理するコールバックなしの Transform 作業リストを作る。
/// @author  Hasegawa Jin
/// @date    2026-10-18
#pragma once
#include <Engine/Scene/Scene.hpp>
#include "WorldTransformMath.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fbzz::scene::transform_detail {
/// @note 親が先に来る並び (親の添字つき) を作り、同じ Scene の同じ階層のあいだは使い回す。
/// @note 1 フレームに 4〜5 回走る全体の再計算で、毎回シーン全体を集め直して親をたどる手間 (9,500 個で 1 回 0.1〜0.2 ms) を省くため。
/// @note 使い回す条件は「同じ Scene・同じ世代 (Clear / 移動で変わる)・同じ階層の版 (作成・破棄・親の付け替え・並べ替えで進む)」。
/// @note GameObject は Scene が unique_ptr で持つのでアドレスは動かず、破棄は必ず階層の版を進めるので、条件が合う間は持っている参照が有効。
class Worklist {
    struct Entry {
        GameObject* object;       ///< 更新する個体。
        std::size_t parentOrder;  ///< 親の m_order 上の位置。ルートは NO_PARENT。
    };
    static constexpr std::size_t NO_PARENT = static_cast<std::size_t>(-1);

    std::vector<Entry> m_order;                       ///< 親が子より先に来る並び。
    const Scene* m_scene = nullptr;                   ///< 並びを作った Scene。
    uint64_t m_sceneGeneration = 0;                   ///< 並びを作ったときの Scene の世代。
    uint64_t m_hierarchyRevision = 0;                 ///< 並びを作ったときの階層の版。
    std::vector<std::size_t> m_orderBySlot;           ///< 作る途中の、Entity の添字から m_order 上の位置。
    std::vector<GameObject*> m_pendingAncestors;      ///< 作る途中の、まだ並べていない祖先。

    static constexpr std::size_t UNVISITED = static_cast<std::size_t>(-1);

    /// @brief 親が先に来る並びを作り直す。Scene の格納順に関わらず、未登録の祖先を上から順に足す。
    void Rebuild(Scene& scene)
    {
        m_order.clear();
        m_orderBySlot.assign(scene.EntitySlotCount(), UNVISITED);
        for (GameObject& object : scene.GameObjects()) {
            if (m_orderBySlot[object.GetID().index] != UNVISITED) {
                continue;
            }
            m_pendingAncestors.clear();
            for (GameObject* current = &object; current; current = current->GetParent()) {
                if (m_orderBySlot[current->GetID().index] != UNVISITED) {
                    break;
                }
                m_pendingAncestors.push_back(current);
            }
            for (auto it = m_pendingAncestors.rbegin(); it != m_pendingAncestors.rend(); ++it) {
                GameObject* current = *it;
                GameObject* parent = current->GetParent();
                m_orderBySlot[current->GetID().index] = m_order.size();
                m_order.push_back({current, parent ? m_orderBySlot[parent->GetID().index] : NO_PARENT});
            }
        }
        m_pendingAncestors.clear();
        m_scene = &scene;
        m_sceneGeneration = scene.GetRenderSceneGeneration();
        m_hierarchyRevision = scene.GetHierarchyRevision();
    }

public:
    /// @brief 走査の並びを用意する。前回と同じ Scene・世代・階層の版なら、作り直さずに使い回す。
    void Collect(Scene& scene)
    {
        if (m_scene == &scene && m_sceneGeneration == scene.GetRenderSceneGeneration()
            && m_hierarchyRevision == scene.GetHierarchyRevision()) {
            return;
        }
        Rebuild(scene);
    }

    /// @brief 親を先に、全個体へ update(個体, 親の Transform または nullptr) を 1 回ずつ呼ぶ。
    /// @pre Collect 後に階層を編集せず、更新関数からコールバックやネストした走査を呼ばない。階層は非循環。
    /// @see Docs/design/script-transform-contract.md
    template<class Update> void Propagate(Update&& update)
    {
        const std::size_t count = m_order.size();
        for (std::size_t index = 0; index < count; ++index) {
            // 1 個ぶんの時間の半分近くが、離れた場所にある姿勢の読み込み待ちになる。計算の間に、先の個体を読み始めておく。
            if (index + world_pose_detail::PREFETCH_DISTANCE < count) {
                world_pose_detail::PrefetchPose(m_order[index + world_pose_detail::PREFETCH_DISTANCE].object->transform);
            }
            const Entry& entry = m_order[index];
            update(*entry.object, entry.parentOrder == NO_PARENT ? nullptr : &m_order[entry.parentOrder].object->transform);
        }
    }

    /// @brief 使い回している並びを捨てる。次の Collect で必ず作り直す。
    void Forget()
    {
        m_order.clear();
        m_scene = nullptr;
    }
};
}
