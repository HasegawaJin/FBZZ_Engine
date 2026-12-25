/// @file    AnimationMaskPreview.cpp
/// @brief   Avatar Mask の IPreviewPanel 実装。
/// @author  Hasegawa Jin
/// @date    2026-08-19
#include <Editor/Panels/Animation/AnimationMaskPreview.hpp>
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <imgui.h>

#include <string>

namespace fbzz::editor {

bool AnimationMaskPreview::DrawPreview(EditorContext& ctx,
                                       std::string_view assetPath,
                                       float previewHeight)
{
    asset::AvatarMaskAsset mask;
    const std::string normalizedPath = NormalizeAssetPath(std::string(assetPath));
    const std::string resolvedPath = asset::AssetManager::ResolveAssetPath(normalizedPath);
    if (!asset::LoadAvatarMaskAsset(
            resolvedPath.empty() ? normalizedPath : resolvedPath, mask)) {
        ImGui::TextDisabled("%s", LOCT("Unable to load Avatar Mask."));
        return false;
    }
    return DrawPreview(ctx, normalizedPath, mask, previewHeight);
}

bool AnimationMaskPreview::DrawPreview(EditorContext& ctx,
                                       std::string_view assetPath,
                                       const asset::AvatarMaskAsset& mask,
                                       float previewHeight)
{
    if (mask.skeletonSourcePath.empty()) {
        ImGui::TextDisabled(LOCT("Specify an FBX as the Skeleton Source."));
        return false;
    }

    return DrawAnimationMaskPreviewWidget(
        ctx, mask.skeletonSourcePath, assetPath, previewHeight, &mask);
}

} // namespace fbzz::editor
