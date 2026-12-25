/// @file    InspectorPanel_AssetTexture.cpp
/// @brief   画像アセット用 Inspector の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include "InspectorCommon.hpp"
#include "../../Material/MaterialAuthoringEditing.hpp"
#include <optional>
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <Editor/Panels/Inspector/InspectorPanel.hpp>
#include <Editor/Panels/Animation/AnimationGraphInspector.hpp>
#include <Editor/Panels/Animation/AnimationMaskPreview.hpp>
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Panels/Preview/CurveAssetPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/Settings/ImportSettingsSchema.hpp>
#include <Editor/Animation/AnimatorMaskAudit.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Authoring/FluidInspector.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Material/MaterialInspectorWidgets.hpp>
#include <Editor/VFX/ParticleMaterialInspector.hpp>
#include <Editor/Inspector/Widgets/PostProcessInspectorWidgets.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/VFX/VfxAssetSummary.hpp>
#include <Editor/Inspector/ImGuiReflector.hpp>
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Audio/Synthesis/Synth.hpp>
#include <Engine/Application.hpp>
#include <Engine/Asset/Data/DataAsset.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Editor/Script/Managed/ManagedDataAssetEditor.hpp>
#include <Editor/UI/Localization.hpp>
#include <Tools/TerrainPaintLibrary.hpp>
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveAsset.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialAsset.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldFile.hpp>
#include <Engine/Asset/RenderSettings/PostProcessProfile.hpp>
#include <Engine/Asset/Audio/SynthAsset.hpp>
#include <Engine/Asset/Terrain/TerrainAsset.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor {

void InspectorPanel::DrawTextureAssetInspector(EditorContext& ctx, const std::string& absPath, const std::string& ext, AssetInspectorState& inspectorState)
{
    ImGui::TextDisabled(LOCT("Type: Texture (%s)"), ext.c_str());
    ImGui::Spacing();

    // 元画像の隣に "<画像>.meta" サイドカーが存在するか確認 (二重拡張子)
    const std::string texDescPath = asset::MetaSidecarPath(absPath);
    const bool hasTexDesc = util::file_io::Exists(
        util::path_util::FromUtf8(texDescPath));

    if (hasTexDesc) {
        ImGui::TextColored({0.3f, 0.9f, 0.3f, 1.0f}, "%s", LOCT(".meta sidecar: found"));
        ImGui::TextDisabled("%s", util::path_util::GetFilename(texDescPath).c_str());
        ImGui::Spacing();
        if (ImGui::Button(LOC("Open .meta Inspector"))) {
            SelectAsset(ctx, texDescPath);
        }
        auto& s_cachedSpriteMetaPath = inspectorState.texture.cachedSpriteMetaPath;
        auto& s_cachedSpriteMetaTime = inspectorState.texture.cachedSpriteMetaTime;
        auto& s_cachedIsSprite = inspectorState.texture.cachedIsSprite;
        std::error_code spriteMetaTimeError;
        const auto spriteMetaTime = std::filesystem::last_write_time(
            texDescPath, spriteMetaTimeError);
        if (s_cachedSpriteMetaPath != texDescPath
            || (!spriteMetaTimeError && s_cachedSpriteMetaTime != spriteMetaTime)) {
            s_cachedSpriteMetaPath = texDescPath;
            s_cachedSpriteMetaTime = spriteMetaTime;
            asset::TextureAsset textureAsset;
            asset::TexDescSerializer serializer;
            s_cachedIsSprite = serializer.Load(texDescPath, textureAsset)
                && IsSpriteTexture(textureAsset.settings.type);
        }
        if (s_cachedIsSprite && ctx.openSpriteEditor) {
            ImGui::SameLine();
            if (ImGui::Button(LOC("Open Sprite Editor"))) {
                ctx.openSpriteEditor(texDescPath);
            }
        }
    } else {
        widgets::NoteText(LOCT("No .meta sidecar for this image."), {1.0f, 0.8f, 0.2f, 1.0f});
        ImGui::Spacing();
        widgets::TextWrapped(
            "%s", LOCT("Creating a .meta lets you control sRGB, compression, "
            "mipmaps and other import settings."));
        ImGui::Spacing();
        if (ImGui::Button(LOC("Create .meta..."))) {
            // GuessTextureType でデフォルト設定を生成して "<画像>.meta" を書き出す
            const asset::TextureType guessedType =
                asset::GuessTextureType(util::path_util::GetFilename(absPath));
            asset::TextureAsset newAsset;
            newAsset.settings   = asset::DefaultSettingsForType(guessedType);
            asset::TexDescSerializer ser;
            if (ser.Save(newAsset, texDescPath)) {
                SelectAsset(ctx, texDescPath);
                ctx.requests.Post(request::RefreshAssetBrowser{});
            }
        }
        ImGui::Spacing();
        widgets::NoteText(LOCT("Or drag directly to a material slot to use with default settings."));
    }
}

} // namespace fbzz::editor
