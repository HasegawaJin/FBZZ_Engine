/// @file    ActiveRenderComponents.hpp
/// @brief   描画対象のコンポーネントをシーンの所有順で列挙する。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once
#include "RenderCandidateLease.hpp"
#include <Engine/Scene/Scene.hpp>
#include <iterator>
#include <span>

namespace fbzz::scene::detail {

/// @brief 列挙開始時の候補 ID を保持し、各要素の所有者とコンポーネントを使う直前に解決する。
/// @note 非アクティブな所有者を除く。無効なコンポーネントの後始末は抽出側が判断する。
template<class Component>
class ActiveRenderComponents {
public:
    struct Entry {
        GameObject& owner; ///< 現在のコンポーネントを持つシーン内の個体。
        Component& component; ///< この反復で参照する現在のコンポーネント。
    };

    class Iterator {
    public:
        Iterator(Scene& scene, std::span<const EntityID> remaining)
            : m_scene(scene), m_remaining(remaining) { Advance(); }

        Entry operator*() const { return {*m_owner, *m_component}; }
        bool operator==(std::default_sentinel_t) const { return m_component == nullptr; }
        Iterator& operator++()
        {
            Advance();
            return *this;
        }

    private:
        void Advance()
        {
            // 前の要素の処理中に削除・無効化された候補もここで除外する。
            m_component = nullptr;
            while (!m_remaining.empty()) {
                const EntityID id = m_remaining.front();
                m_remaining = m_remaining.subspan(1);
                m_owner = m_scene.GetGameObject(id);
                if (!m_owner || !m_owner->activeInHierarchy()) {
                    continue;
                }
                m_component = m_owner->GetComponent<Component>();
                if (m_component) {
                    return;
                }
            }
        }

        Scene& m_scene; ///< 候補 ID の現在の所有者を解決するシーン。
        std::span<const EntityID> m_remaining; ///< リース内でまだ調べていない候補。
        GameObject* m_owner = nullptr; ///< 現在の候補の所有者。
        Component* m_component = nullptr; ///< 現在の候補。終端では空。
    };

    explicit ActiveRenderComponents(Scene& scene) : m_scene(scene)
    {
        const auto candidates = scene.GetEntities<Component>();
        auto& ordered = m_candidates.Entities();
        ordered.assign(candidates.begin(), candidates.end());
        scene.SortEntitiesBySceneOrder(ordered);
    }

    // 範囲 for が名前で検索する標準の入口。
    // NOLINTNEXTLINE(readability-identifier-naming)
    Iterator begin() { return Iterator(m_scene, m_candidates.Entities()); }
    // NOLINTNEXTLINE(readability-identifier-naming)
    std::default_sentinel_t end() const { return {}; }

private:
    Scene& m_scene; ///< 列挙対象のシーン。
    RenderCandidateLease m_candidates; ///< 同じスレッドから再入しても独立した候補 ID の作業領域。
};

} // namespace fbzz::scene::detail
