/// @file    ManagedObjectRegistry.cpp
/// @brief   object token の双方向照会と寿命終了時の有界な回収。
/// @author  Hasegawa Jin
/// @date    2026-10-05
#include "ManagedObjectRegistry.hpp"
#include <Engine/Scene/Scene.hpp>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace fbzz::scene::managed_detail {
ManagedObjectGuid::ManagedObjectGuid(const std::string& value)
{
    if (value.size() != UUID_LENGTH) {
        m_other = std::make_unique<const std::string>(value);
        return;
    }
    std::memcpy(m_text.data(), value.data(), UUID_LENGTH);
}
bool ManagedObjectGuid::Matches(const std::string& value) const
{
    if (m_other) {
        return *m_other == value;
    }
    return value.size() == UUID_LENGTH && std::memcmp(m_text.data(), value.data(), UUID_LENGTH) == 0;
}

struct ManagedObjectRegistry::Impl {
    struct SceneRecords {
        uint64_t lifetime = 0;
        std::unordered_map<uint32_t, uint64_t> slots;
    };
    /// @brief 最近引いた記録への近道 1 件。
    struct RecentRecord {
        uint64_t token = 0; ///< 引いた token。発行しない 0 は空き。
        const Record* record = nullptr; ///< records の中の記録。消すまで場所は変わらない。
    };
    static constexpr size_t RECENT_COUNT = 1024; ///< 近道の枠の数。1 フレームに呼び出される個体の数より大きい 2 の累乗。

    uint64_t nextToken = 1;
    std::unordered_map<uint64_t, Record> records;
    std::unordered_map<Scene*, SceneRecords> scenes;
    std::array<RecentRecord, RECENT_COUNT> recent{}; ///< token の下位ビットで枠を選ぶ近道。C# の呼び出しは毎回 token を引くので、表の検索を省く。

    /// @brief 記録を消す。近道に残っていれば一緒に外し、消した記録を指したままにしない。
    /// @param[in] token 消す記録の token。
    void EraseRecord(uint64_t token)
    {
        RecentRecord& entry = recent[token % RECENT_COUNT];
        if (entry.token == token) {
            entry = {};
        }
        records.erase(token);
    }
};
ManagedObjectRegistry::ManagedObjectRegistry() : m_impl(std::make_unique<Impl>()) {}
ManagedObjectRegistry::~ManagedObjectRegistry() = default;

uint64_t ManagedObjectRegistry::Register(Scene& scene, GameObject& object)
{
    if (object.GetScene() != &scene || !object.IsValid()) {
        return 0;
    }
    const uint64_t lifetime = scene.GetRenderSceneGeneration();
    auto existing = m_impl->scenes.find(&scene);
    if (existing != m_impl->scenes.end() && existing->second.lifetime != lifetime) {
        RetireScene(scene);
    }
    auto& bucket = m_impl->scenes[&scene];
    bucket.lifetime = lifetime;
    const EntityID entity = object.GetID();
    auto slot = bucket.slots.find(entity.index);
    if (slot != bucket.slots.end()) {
        const auto* record = Find(slot->second);
        if (record && record->entity == entity && record->guid.Matches(object.instanceId)) {
            return slot->second;
        }
        m_impl->EraseRecord(slot->second);
    }
    const uint64_t token = m_impl->nextToken++;
    assert(token != 0 && "Managed object identity exhausted");
    if (token == 0) {
        std::abort();
    }
    m_impl->records.emplace(token, Record{&scene, lifetime, entity, ManagedObjectGuid(object.instanceId)});
    bucket.slots[entity.index] = token;
    return token;
}
const ManagedObjectRegistry::Record* ManagedObjectRegistry::Find(uint64_t token) const
{
    auto& entry = m_impl->recent[token % Impl::RECENT_COUNT];
    if (entry.token == token) {
        return entry.record;
    }
    const auto found = m_impl->records.find(token);
    if (found == m_impl->records.end()) {
        return nullptr;
    }
    entry = {token, &found->second};
    return entry.record;
}
GameObject* ManagedObjectRegistry::Resolve(Scene& scene, uint64_t token) const
{
    const auto* record = Find(token);
    if (!record || record->scene != &scene || record->sceneGeneration != scene.GetRenderSceneGeneration()) {
        return nullptr;
    }
    GameObject* object = scene.GetGameObject(record->entity);
    return object && record->guid.Matches(object->instanceId) ? object : nullptr;
}
void ManagedObjectRegistry::RetireObject(Scene& scene, EntityID entity)
{
    const auto bucket = m_impl->scenes.find(&scene);
    if (bucket == m_impl->scenes.end()) {
        return;
    }
    const auto slot = bucket->second.slots.find(entity.index);
    if (slot == bucket->second.slots.end()) {
        return;
    }
    const auto* record = Find(slot->second);
    if (record && record->entity != entity) {
        return;
    }
    m_impl->EraseRecord(slot->second);
    bucket->second.slots.erase(slot);
    if (bucket->second.slots.empty()) {
        m_impl->scenes.erase(bucket);
    }
}
void ManagedObjectRegistry::RetireScene(Scene& scene)
{
    const auto bucket = m_impl->scenes.find(&scene);
    if (bucket == m_impl->scenes.end()) {
        return;
    }
    for (const auto& [index, token] : bucket->second.slots) {
        m_impl->EraseRecord(token);
    }
    m_impl->scenes.erase(bucket);
}
void ManagedObjectRegistry::Clear()
{
    m_impl->recent.fill({});
    m_impl->records.clear();
    m_impl->scenes.clear();
}
size_t ManagedObjectRegistry::Count() const
{
    return m_impl->records.size();
}
} // namespace fbzz::scene::managed_detail
