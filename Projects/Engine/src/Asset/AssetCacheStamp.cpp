/// @file    AssetCacheStamp.cpp
/// @brief   アセットの解決結果をキャッシュした時点の版の取得。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#include <Engine/Asset/AssetCacheStamp.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>

namespace fbzz::asset {

AssetCacheStamp AssetCacheStamp::Current()
{
    return {.assetGeneration = AssetManager::GetAssetGeneration(), .indexRevision = AssetDatabase::Revision()};
}

AssetCacheStamp AssetCacheStamp::Current(const renderer::ResourceManager& resources)
{
    auto stamp = Current();
    stamp.shaders = renderer::ShaderEpoch::Current(resources);
    return stamp;
}

} // namespace fbzz::asset
