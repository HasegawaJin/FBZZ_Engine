/// @file    ManagedInstanceTable.cpp
/// @brief   生存する Adapter の登録と世代ごとの生存確認。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ManagedInstanceTable.hpp"
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>

namespace fbzz::scene {

void ManagedInstanceTable::AddAdapter(uint64_t ownerId, ManagedScriptAdapter* adapter)
{
    adapters.emplace(ownerId, adapter);
    adapterLookup.emplace(adapter, adapter);
}

bool ManagedInstanceTable::HasAdapterOfGeneration(uint64_t generation) const
{
    return std::any_of(adapters.begin(), adapters.end(),
        [generation](const auto& item) { return item.second->Generation() == generation; });
}

}
