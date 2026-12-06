/// @file    AssetSession.cpp
/// @brief   アセット状態の寿命を区切る AssetSession の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include <Engine/Asset/Registry/AssetSession.hpp>

namespace fbzz::asset {

AssetSession::AssetSession(renderer::ResourceManager& resources, const std::string& basePath)
{
    AssetManager::Init(resources, basePath);
}

AssetSession::~AssetSession()
{
    AssetManager::UnloadAll();
}

} // namespace fbzz::asset
