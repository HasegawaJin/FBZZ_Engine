/// @file    AnimatorControllerImporter.hpp
/// @brief   .animcontroller TOML → AnimatorControllerAsset ローダー。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Engine/Asset/Import/IAssetImporter.hpp>

namespace fbzz::asset {

class AnimatorControllerImporter final : public IAssetImporter<AnimatorControllerAsset> {
public:
    /// @brief コントローラーのファイルを読み込む。失敗すれば null。
    [[nodiscard]] FBZZ_ENGINE_API std::unique_ptr<AnimatorControllerAsset> Import(
        const std::string&         absPath,
        renderer::ResourceManager* resources) override;
};

} // namespace fbzz::asset
