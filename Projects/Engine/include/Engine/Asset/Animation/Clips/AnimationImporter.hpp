/// @file    AnimationImporter.hpp
/// @brief   .anim バイナリ → AnimationClip ローダー。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/Import/IAssetImporter.hpp>

namespace fbzz::asset {

class AnimationImporter final : public IAssetImporter<AnimationClip> {
public:
    /// @brief .anim を読み込んでクリップを作る。失敗すれば null。
    [[nodiscard]] FBZZ_ENGINE_API std::unique_ptr<AnimationClip> Import(
        const std::string&         absPath,
        renderer::ResourceManager* resources) override;
};

} // namespace fbzz::asset
