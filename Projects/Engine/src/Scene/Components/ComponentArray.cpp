/// @file    ComponentArray.cpp
/// @brief   ComponentChunkStorage の実装と、Component の寿命識別値の発行。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Engine/Scene/Components/ComponentArray.hpp>

#include <atomic>
#include <cassert>
#include <cstdlib>

namespace fbzz::scene {

namespace {
std::atomic<uint64_t> s_componentLifetime{0};
}

uint64_t AllocateComponentLifetime()
{
    const uint64_t lifetime = s_componentLifetime.fetch_add(1, std::memory_order_relaxed) + 1;
    assert(lifetime != 0 && "Component lifetime identity exhausted");
    if (lifetime == 0) {
        std::abort();
    }
    return lifetime;
}

ComponentChunkStorage::ComponentChunkStorage() = default;
ComponentChunkStorage::~ComponentChunkStorage() = default;
ComponentChunkStorage::ComponentChunkStorage(ComponentChunkStorage&& other) noexcept = default;
ComponentChunkStorage& ComponentChunkStorage::operator=(ComponentChunkStorage&& other) noexcept = default;
void ComponentChunkStorage::Add(void* memory, void (*deleter)(void*))
{
    m_chunks.emplace_back(memory, deleter);
}
void ComponentChunkStorage::Clear()
{
    m_chunks.clear();
}
size_t ComponentChunkStorage::Count() const
{
    return m_chunks.size();
}
void* ComponentChunkStorage::Get(size_t index) const
{
    return m_chunks[index].get();
}
}
