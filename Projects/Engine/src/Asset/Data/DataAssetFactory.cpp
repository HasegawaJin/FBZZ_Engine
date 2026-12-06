/// @file    DataAssetFactory.cpp
/// @brief   DataAsset 型名から生成関数を引くレジストリ実装。
/// @author  Hasegawa Jin
/// @date    2026-07-01
///
/// @note DataAssetRegistry は .fzdata の型名から復元に使うファクトリーを選ぶ。
#include <Engine/Asset/Data/DataAssetFactory.hpp>
#include <algorithm>
#include <cstdint>
#include <unordered_map>

namespace fbzz::asset {

namespace {

std::unordered_map<std::string, detail::CreatedDataAsset (*)()>& Registry()
{
    static std::unordered_map<std::string, detail::CreatedDataAsset (*)()> registry;
    return registry;
}

std::uint64_t& Epoch()
{
    static std::uint64_t epoch = 0;
    return epoch;
}

}

bool DataAssetFactory::RegisterNative(const std::string& typeName, NativeFactory factory)
{
    if (typeName.empty() || factory == nullptr) {
        return false;
    }

    Registry()[typeName] = factory;
    ++Epoch();
    return true;
}

detail::CreatedDataAsset detail::CreateDataAsset(const std::string& typeName)
{
    const auto& registry = Registry();
    const auto found = registry.find(typeName);
    if (found == registry.end()) {
        return {};
    }
    return found->second();
}

std::unique_ptr<DataAsset> DataAssetFactory::Create(const std::string& typeName)
{
    return detail::CreateDataAsset(typeName).asset;
}

std::uint64_t DataAssetFactory::RegistrationEpoch()
{
    return Epoch();
}

std::vector<std::string> DataAssetFactory::RegisteredTypeNames()
{
    std::vector<std::string> names;
    auto& registry = Registry();
    names.reserve(registry.size());
    for (const auto& [typeName, factory] : registry) {
        if (!typeName.empty() && factory != nullptr) {
            names.push_back(typeName);
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

}
