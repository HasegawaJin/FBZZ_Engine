/// @file    AnimatorControllerImporter.cpp
/// @brief   .animcontroller TOML → AnimatorControllerAsset ローダー (LoadAnimatorControllerAsset ラッパー)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Engine/Asset/Animation/Controllers/AnimatorControllerImporter.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Core/Logger/Logger.hpp>

namespace fbzz::asset {

std::unique_ptr<AnimatorControllerAsset> AnimatorControllerImporter::Import(
    const std::string&         absPath,
    renderer::ResourceManager* /*resources*/)
{
    auto asset = std::make_unique<AnimatorControllerAsset>();
    if (!LoadAnimatorControllerAsset(absPath, *asset)) {
        FBZZ_LOG_WARN("AnimatorControllerImporter: failed to load [%s]", absPath.c_str());
        return nullptr;
    }
    return asset;
}

} // namespace fbzz::asset
