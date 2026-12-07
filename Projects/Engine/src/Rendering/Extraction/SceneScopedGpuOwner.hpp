/// @file    SceneScopedGpuOwner.hpp
/// @brief   Scene 世代ごとの GPU キャッシュを持つ ResourceManager 単位の持ち主の共通部。
/// @author  Hasegawa Jin
/// @date    2026-12-07

/// @note 使い方: Entry を定義して SceneScopedGpuOwner<Entry> を継承した型を作り、
/// @note ResourceLifetime::AcquireOwnedSystem<T>() で得る。Entry は ReleaseGpu(ResourceManager&) を持つこと。
/// @note Entity 単位の解放が要る Entry は OnEntityReleased(uint64_t sceneGeneration, EntityID, SceneGpuEntityKind, ResourceManager&) も持つ。
/// @note Scene の解放は SceneReleaseNotifier の通知で受け、Reset では ReleaseResources が全 Entry を返す。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Engine/Scene/Rendering/SceneReleaseNotifier.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace fbzz::scene {

/// @brief Scene 世代 → Entry の表を持ち、Scene 解放の通知と Reset で GPU 資源を返す持ち主。
/// @tparam Entry 世代ごとのキャッシュ。ReleaseGpu(ResourceManager&) を持ち、引数なしで構築できる型。
template<class Entry>
class SceneScopedGpuOwner : public renderer::IGpuResourceOwner, public ISceneReleaseListener {
public:
    SceneScopedGpuOwner() : m_subscription(*this) {}

    /// @brief 世代の Entry を返す。無ければ作る。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    [[nodiscard]] Entry& Acquire(uint64_t sceneGeneration)
    {
        auto& slot = m_entries[sceneGeneration];
        if (!slot) {
            slot = std::make_unique<Entry>();
        }
        return *slot;
    }

    /// @brief 世代の Entry があれば返す。無ければ null。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    [[nodiscard]] Entry* Find(uint64_t sceneGeneration)
    {
        const auto found = m_entries.find(sceneGeneration);
        return found == m_entries.end() ? nullptr : found->second.get();
    }

    /// @brief 全世代の Entry を渡す。
    /// @param[in] visit Entry& (と世代) を受ける関数。
    template<class Visit>
    void ForEachEntry(Visit&& visit)
    {
        for (auto& [generation, entry] : m_entries) {
            visit(generation, *entry);
        }
    }

    /// @brief 抱えている Scene 世代の数。テスト用。
    [[nodiscard]] size_t EntryCount() const { return m_entries.size(); }

    void CreateResources(renderer::ResourceManager& resources) override
    {
        m_resources = &resources;
    }

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        for (auto& [generation, entry] : m_entries) {
            entry->ReleaseGpu(resources);
        }
        m_entries.clear();
    }

    void OnSceneReleased(uint64_t sceneGeneration) override
    {
        const auto found = m_entries.find(sceneGeneration);
        if (found == m_entries.end()) {
            return;
        }
        if (m_resources) {
            found->second->ReleaseGpu(*m_resources);
        }
        m_entries.erase(found);
    }

    void OnEntityReleased(uint64_t sceneGeneration, EntityID entity, SceneGpuEntityKind kind) override
    {
        if constexpr (requires(Entry& entry, renderer::ResourceManager& resources) {
                          entry.OnEntityReleased(sceneGeneration, entity, kind, resources);
                      }) {
            const auto found = m_entries.find(sceneGeneration);
            if (found != m_entries.end() && m_resources) {
                found->second->OnEntityReleased(sceneGeneration, entity, kind, *m_resources);
            }
        }
    }

private:
    renderer::ResourceManager* m_resources = nullptr; ///< CreateResources で受けた作成先。非所有。Manager の破棄で持ち主も消える。
    std::unordered_map<uint64_t, std::unique_ptr<Entry>> m_entries; ///< Scene 世代ごとの Entry。
    SceneReleaseSubscription m_subscription; ///< Scene 解放の購読。持ち主の破棄で外れる。
};

} // namespace fbzz::scene
