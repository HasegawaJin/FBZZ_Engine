/// @file    InspectorPanel_AssetTextureImportSections.cpp
/// @brief   テクスチャ (.tex) の Import Settings を UI セクションごとの関数で描く。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InspectorImportSettingsSections.hpp"
#include "InspectorCommon.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <Editor/Import/Settings/ImportSettingsSchema.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <system_error>

namespace fbzz::editor::inspector_import {

namespace {

/// @brief .tex の更新・破棄・対象変更に合わせて draft を読み込み直す。
/// @return このフレームでディスクから読み直したら true (Sanitize はこのときだけ走らせる)。
bool SyncTextureDraft(TextureImportInspectorState& state, const std::string& absPath, const std::string& sourcePath)
{
    auto& textureDraft = state.draft;
    auto& textureDiscardEpoch = state.discardEpoch;
    auto& s_texPath = state.path;
    auto& s_texWriteTime = state.writeTime;
    std::error_code texTimeError;
    const auto currentTexWriteTime = std::filesystem::last_write_time(absPath, texTimeError);
    const bool externallyUpdated = !texTimeError
        && currentTexWriteTime != s_texWriteTime
        && !AssetDirtyRegistry::IsDirty(absPath);
    // 「今フレームでディスクから読み直したか」。Sanitize はこのタイミングだけ走らせる
    // (毎フレーム正すと、値を触っている最中に書き戻してしまう)。
    bool texJustLoaded = false;
    if (!textureDraft || s_texPath != absPath || externallyUpdated
        || textureDiscardEpoch != AssetDirtyRegistry::DiscardEpoch()) {
        s_texPath = absPath;
        textureDraft = AssetDirtyRegistry::FindDraft<asset::TextureAsset>(absPath);
        if (!textureDraft) {
            textureDraft = std::make_shared<asset::TextureAsset>();
            asset::TexDescSerializer ser;
            if (!ser.Load(absPath, *textureDraft)) {
                textureDraft->settings = asset::DefaultSettingsForType(
                    asset::GuessTextureType(util::path_util::GetFilename(sourcePath)));
            }
            textureDraft->sourcePath = sourcePath;
            texJustLoaded = true;
        }
        s_texWriteTime = currentTexWriteTime;
        textureDiscardEpoch = AssetDirtyRegistry::DiscardEpoch();
    }
    return texJustLoaded;
}

/// @brief 画像選択から Sprite Editor までを 1 クリックにするボタンを描く。
void DrawSpriteEditorShortcut(EditorContext& ctx, const std::string& absPath, const std::string& sourcePath,
                              asset::TextureAsset& s_texAsset, ImportCategory texCategory)
{
    auto& s = s_texAsset.settings;
    // 画像選択から Sprite Editor までを 1 クリックにする。
    // Texture Type の変更と .meta 作成を別々に要求せず、前処理を安全にまとめて行う。
    // Sprite として扱えない分類 (.hdr / .exr / .dds) では導線ごと出さない。押しても
    // Sanitize で Sprite 型が戻されるだけで、何も起きないボタンになるため。
    if (ctx.openSpriteEditor && IsTextureTypeAllowed(texCategory, asset::TextureType::Sprite)) {
        const bool hasPendingInspectorEdits = AssetDirtyRegistry::IsDirty(absPath);
        if (hasPendingInspectorEdits) {
            ImGui::BeginDisabled();
        }
        const char* spriteEditorLabel = IsSpriteTexture(s.type)
            ? "Open Sprite Editor"
            : LOCT("Convert to Sprite & Open");
        if (ImGui::Button(spriteEditorLabel)) {
            if (!IsSpriteTexture(s.type)) {
                s = asset::DefaultSettingsForType(asset::TextureType::Sprite);
            }
            if (s.sprites.empty()) {
                asset::SpriteRect sprite;
                sprite.id = util::GenerateUUID();
                sprite.name = util::path_util::ToUtf8(
                    util::path_util::FromUtf8(sourcePath).stem());
                s.sprites.push_back(std::move(sprite));
            }
            asset::TexDescSerializer serializer;
            if (serializer.Save(s_texAsset, absPath)) {
                AssetDirtyRegistry::MarkClean(absPath);
                ctx.requests.Post(request::RefreshAssetBrowser{});
                ctx.openSpriteEditor(absPath);
            }
        }
        if (hasPendingInspectorEdits) {
            ImGui::EndDisabled();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(hasPendingInspectorEdits
                ? LOCT("Apply or Revert the current Import Settings first")
                : LOCT("Create Sprite import settings and open Sprite Editor"));
        }
        ImGui::Spacing();
    }
}

/// @brief Sprite の Mode / Slice / Rect 一覧を描く。
/// @return 値が変わったら true。
bool DrawSpriteSettings(EditorContext& ctx, TextureImportInspectorState& state, const std::string& absPath,
                        asset::TextureImportSettings& s)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Sprite"));
    static constexpr const char* kSpriteModeNames[] = { "Single", "Multiple" };
    int spriteMode = static_cast<int>(s.spriteMode);
    if (property::Combo("Sprite Mode", &spriteMode, kSpriteModeNames, 2)) {
        s.spriteMode = static_cast<asset::SpriteMode>(spriteMode);
        dirty = true;
    }
    dirty |= ImGui::DragFloat(
        LOC("Pixels Per Unit"), &s.pixelsPerUnit, 1.0f, 0.001f, 10000.0f, "%.1f");

    const std::string imagePath =
        absPath.size() > 5 ? absPath.substr(0, absPath.size() - 5) : std::string{};
    const std::string baseName = util::path_util::ToUtf8(
        util::path_util::FromUtf8(imagePath).stem());
    if (s.sprites.empty()) {
        asset::SpriteRect sprite;
        sprite.id = util::GenerateUUID();
        sprite.name = baseName.empty() ? "Sprite" : baseName;
        s.sprites.push_back(std::move(sprite));
        dirty = true;
    }
    if (s.spriteMode == asset::SpriteMode::Single && s.sprites.size() > 1) {
        s.sprites.resize(1);
        dirty = true;
    }

    if (s.spriteMode == asset::SpriteMode::Multiple) {
        auto& s_sliceColumns = state.sliceColumns;
        auto& s_sliceRows = state.sliceRows;
        ImGui::SeparatorText(LOC("Slice"));
        ImGui::SetNextItemWidth(90.0f);
        property::InputInt("Columns", &s_sliceColumns);
        ImGui::SetNextItemWidth(90.0f);
        property::InputInt("Rows", &s_sliceRows);
        s_sliceColumns = std::clamp(s_sliceColumns, 1, 64);
        s_sliceRows = std::clamp(s_sliceRows, 1, 64);

        uint32_t textureWidth = 0;
        uint32_t textureHeight = 0;
        if (ctx.resources != nullptr) {
            const auto textureHandle = ctx.resources->Textures().Load(imagePath);
            if (const renderer::ITexture* texture = ctx.resources->Get(textureHandle)) {
                textureWidth = texture->GetSourceWidth();
                textureHeight = texture->GetSourceHeight();
            }
        }
        const bool canSlice = textureWidth > 0 && textureHeight > 0;
        if (!canSlice) {
            ImGui::BeginDisabled();
        }
        if (ImGui::Button(LOC("Slice Grid"))) {
            const int sliceColumns = std::min(
                s_sliceColumns, static_cast<int>(textureWidth));
            const int sliceRows = std::min(
                s_sliceRows, static_cast<int>(textureHeight));
            s.sprites.clear();
            const uint32_t cellWidth =
                textureWidth / static_cast<uint32_t>(sliceColumns);
            const uint32_t cellHeight =
                textureHeight / static_cast<uint32_t>(sliceRows);
            for (int row = 0; row < sliceRows; ++row) {
                for (int column = 0; column < sliceColumns; ++column) {
                    asset::SpriteRect sprite;
                    sprite.id = util::GenerateUUID();
                    sprite.name = baseName + "_" + std::to_string(
                        row * sliceColumns + column);
                    sprite.x = static_cast<uint32_t>(column) * cellWidth;
                    sprite.y = static_cast<uint32_t>(row) * cellHeight;
                    sprite.width = column == sliceColumns - 1
                        ? textureWidth - sprite.x : cellWidth;
                    sprite.height = row == sliceRows - 1
                        ? textureHeight - sprite.y : cellHeight;
                    s.sprites.push_back(std::move(sprite));
                }
            }
            dirty = true;
        }
        if (!canSlice) {
            ImGui::EndDisabled();
        }
        if (!canSlice) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", LOCT("Texture preview must be loadable"));
        }
        ImGui::SameLine();
        if (ImGui::Button(LOC("Add Sprite"))) {
            asset::SpriteRect sprite;
            sprite.id = util::GenerateUUID();
            sprite.name = baseName + "_" + std::to_string(s.sprites.size());
            s.sprites.push_back(std::move(sprite));
            dirty = true;
        }
    }

    ImGui::SeparatorText(LOC("Sprite Rects"));
    int removeIndex = -1;
    for (int i = 0; i < static_cast<int>(s.sprites.size()); ++i) {
        asset::SpriteRect& sprite = s.sprites[static_cast<size_t>(i)];
        ImGui::PushID(i);
        const std::string header = sprite.name.empty()
            ? "Sprite " + std::to_string(i) : sprite.name;
        if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            char nameBuffer[256];
            std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", sprite.name.c_str());
            const std::string nameBeforeEdit = sprite.name;
            const bool spriteNameChanged =
                property::InputText("Name", nameBuffer, sizeof(nameBuffer));
            if (spriteNameChanged) {
                sprite.name = nameBuffer;
                dirty = true;
            }
            if (s.spriteMode == asset::SpriteMode::Multiple) {
                int rect[4] = {
                    static_cast<int>(sprite.x), static_cast<int>(sprite.y),
                    static_cast<int>(sprite.width), static_cast<int>(sprite.height)
                };
                if (ImGui::InputInt4(LOC("Rect (x,y,w,h)"), rect)) {
                    sprite.x = static_cast<uint32_t>(std::max(0, rect[0]));
                    sprite.y = static_cast<uint32_t>(std::max(0, rect[1]));
                    sprite.width = static_cast<uint32_t>(std::max(0, rect[2]));
                    sprite.height = static_cast<uint32_t>(std::max(0, rect[3]));
                    dirty = true;
                }
            } else {
                ImGui::TextDisabled("%s", LOCT("Rect: Full Texture"));
            }
            float pivot[2] = { sprite.pivotX, sprite.pivotY };
            if (widgets::DragAxes("Pivot", pivot, 2, 0.01f, 0.0f, 1.0f)) {
                sprite.pivotX = std::clamp(pivot[0], 0.0f, 1.0f);
                sprite.pivotY = std::clamp(pivot[1], 0.0f, 1.0f);
                dirty = true;
            }
            float border[4] = {
                sprite.borderLeft, sprite.borderTop,
                sprite.borderRight, sprite.borderBottom
            };
            if (property::DragFloat4("Border (L,T,R,B)", border, 1.0f, 0.0f, 16384.0f)) {
                sprite.borderLeft = std::max(0.0f, border[0]);
                sprite.borderTop = std::max(0.0f, border[1]);
                sprite.borderRight = std::max(0.0f, border[2]);
                sprite.borderBottom = std::max(0.0f, border[3]);
                dirty = true;
            }
            if (s.spriteMode == asset::SpriteMode::Multiple
                && ImGui::Button(LOC("Remove"))) {
                removeIndex = i;
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removeIndex >= 0) {
        s.sprites.erase(s.sprites.begin() + removeIndex);
        dirty = true;
    }
    return dirty;
}

/// @brief 圧縮フォーマットと品質を描く。
/// @return 値が変わったら true。
bool DrawCompressionSettings(asset::TextureImportSettings& s, ImportCategory texCategory)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Compression"));
    // 選択肢は型ごとに絞る (法線に BC1、HDR に BC7 等は破綻するため出さない)。
    if (DrawCompressionCombo("Format", texCategory, s.type, s.compression)) {
        dirty = true;
    }
    static constexpr const char* kQualNames[] = { "Fast", "Standard", "High" };
    int qualIdx = static_cast<int>(s.compressionQuality);
    if (property::Combo("Quality", &qualIdx, kQualNames, 3)) {
        s.compressionQuality = static_cast<asset::CompQuality>(qualIdx);
        dirty = true;
    }
    return dirty;
}

/// @brief ミップマップの設定を描く。
/// @return 値が変わったら true。
bool DrawMipmapSettings(asset::TextureImportSettings& s, const TextureFieldMask& texMask)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Mipmaps"));
    dirty |= property::Checkbox("Mipmaps", &s.mipmaps);
    if (texMask.mipDetail) {
        static constexpr const char* kMipFilterNames[] = { "Box", "Kaiser", "Lanczos" };
        int mipFIdx = static_cast<int>(s.mipFilter);
        if (property::Combo("Mip Filter", &mipFIdx, kMipFilterNames, 3)) {
            s.mipFilter = static_cast<asset::MipFilter>(mipFIdx);
            dirty = true;
        }
        dirty |= property::DragFloat("Mip Sharpen", &s.mipSharpen, 0.01f, 0.0f, 4.0f);
        dirty |= property::DragFloat("Mip Bias",    &s.mipBias,    0.01f, -4.0f, 4.0f);
    }
    // 縮小で崩れた法線の再正規化。法線マップ以外では効果がない。
    if (texMask.normalizeMips) {
        dirty |= property::Checkbox("Normalize Mipmaps", &s.normalizeMipmaps);
    }
    return dirty;
}

/// @brief 法線マップの Flip Green を描く。
/// @return 値が変わったら true。
bool DrawNormalMapSettings(asset::TextureImportSettings& s)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Normal Map"));
    dirty |= property::Checkbox("Flip Green (OpenGL)", &s.flipGreen);
    return dirty;
}

/// @brief サンプラー (Wrap / Aniso) を描く。
/// @return 値が変わったら true。
bool DrawSamplingSettings(asset::TextureImportSettings& s)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Sampling"));
    static constexpr const char* kWrapNames[] = { "Repeat", "Clamp", "Mirror", "Border" };
    int wrapU = static_cast<int>(s.wrapU);
    int wrapV = static_cast<int>(s.wrapV);
    if (property::Combo("Wrap U", &wrapU, kWrapNames, 4)) {
        s.wrapU = static_cast<asset::TextureWrap>(wrapU);
        dirty = true;
    }
    if (property::Combo("Wrap V", &wrapV, kWrapNames, 4)) {
        s.wrapV = static_cast<asset::TextureWrap>(wrapV);
        dirty = true;
    }
    int anisoLv = static_cast<int>(s.anisoLevel);
    if (property::SliderInt("Aniso Level", &anisoLv, 1, 16)) {
        s.anisoLevel = static_cast<uint32_t>(anisoLv);
        dirty = true;
    }
    return dirty;
}

/// @brief 最大解像度を描く。
/// @return 値が変わったら true。
bool DrawResolutionSettings(asset::TextureImportSettings& s)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Resolution"));
    int maxSize = static_cast<int>(s.maxSize);
    if (property::InputInt("Max Size", &maxSize)) {
        s.maxSize = static_cast<uint32_t>(std::max(1, maxSize));
        dirty = true;
    }
    return dirty;
}

/// @brief アルファの合成方式を描く。
/// @return 値が変わったら true。
bool DrawAlphaSettings(asset::TextureImportSettings& s)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Alpha"));
    static constexpr const char* kAlphaNames[] = { "Straight", "Premultiplied", "None" };
    int alphaIdx = static_cast<int>(s.alphaMode);
    if (property::Combo("Alpha Mode", &alphaIdx, kAlphaNames, 3)) {
        s.alphaMode = static_cast<asset::AlphaMode>(alphaIdx);
        dirty = true;
    }
    dirty |= property::Checkbox("Alpha Dither", &s.alphaDither);
    return dirty;
}

/// @brief 変更を Dirty 登録し、Apply / Revert ボタンと Modified 表示を描く。
void DrawTextureApplyBar(EditorContext& ctx, const std::string& absPath, const std::string& sourcePath,
                         const std::shared_ptr<asset::TextureAsset>& textureDraft, bool dirty)
{
    auto& s_texAsset = *textureDraft;
    ImGui::Spacing();
    const bool isTxDirty = AssetDirtyRegistry::IsDirty(absPath) || dirty;
    if (dirty) {
        AssetDirtyRegistry::RegisterDraft(
            absPath,
            util::path_util::GetFilename(absPath),
            "TEX", textureDraft,
            [path = absPath](const asset::TextureAsset& textureAsset) {
                asset::TexDescSerializer ser;
                return ser.Save(textureAsset, path);
            });
    }

    if (ImGui::Button(LOC("Apply")) || (isTxDirty && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))) {
        asset::TexDescSerializer ser;
        if (ser.Save(s_texAsset, absPath)) {
            AssetDirtyRegistry::MarkClean(absPath);
            if (ctx.resources) {
                ctx.resources->Textures().ReloadLoaded(sourcePath);
            }
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Revert"))) {
        asset::TexDescSerializer ser;
        s_texAsset = {};
        if (!ser.Load(absPath, s_texAsset)) {
            s_texAsset.settings = asset::DefaultSettingsForType(
                asset::GuessTextureType(util::path_util::GetFilename(sourcePath)));
        }
        s_texAsset.sourcePath = sourcePath;
        AssetDirtyRegistry::MarkClean(absPath);
    }
    if (isTxDirty) {
        ImGui::SameLine();
        ImGui::TextColored({1.0f, 0.8f, 0.2f, 1.0f}, "%s", LOCT("Modified"));
    }
}

} // namespace

void DrawTextureImportSettings(EditorContext& ctx, const std::string& absPath, const std::string& sourcePath,
                               TextureImportInspectorState& state)
{
    widgets::NoteText(LOCT("Type: Texture Import Settings"));
    ImGui::Spacing();

    // TexDescSerializer で読み込んで設定を表示・編集できるようにする
    const bool texJustLoaded = SyncTextureDraft(state, absPath, sourcePath);
    auto& s_texAsset = *state.draft;
    bool dirty = false;

    ImGui::SeparatorText(LOC("Source"));
    ImGui::TextUnformatted(s_texAsset.sourcePath.c_str());

    ImGui::SeparatorText(LOC("Import Settings"));
    auto& s = s_texAsset.settings;

    // 元画像の拡張子で分類し、この分類で意味を持つ項目だけを描く。全項目を無条件に
    // 並べると .hdr に sRGB/BC7 のような効きようがない設定が出る。表示の絞り込みと
    // 保存値の整合 (Sanitize) を同じ判定表から導く。
    const ImportCategory texCategory = CategoryForExtension(
        util::StringUtils::ToLower(util::path_util::GetExtension(sourcePath)));
    if (texJustLoaded) {
        SanitizeTextureSettings(texCategory, s);
    }
    const TextureFieldMask texMask = TextureFieldsFor(texCategory, s);

    ImGui::TextDisabled(LOCT("Category: %s"), ImportCategoryLabel(texCategory));

    DrawSpriteEditorShortcut(ctx, absPath, sourcePath, s_texAsset, texCategory);

    if (DrawTextureTypeCombo("Type", texCategory, s.type)) {
        // デフォルトを再適用
        s = asset::DefaultSettingsForType(s.type);
        SanitizeTextureSettings(texCategory, s);
        dirty = true;
    }
    // sRGB はガンマ付きカラーにしか意味がない。法線・データマスク・HDR では出さない。
    if (texMask.srgb) {
        dirty |= property::Checkbox("sRGB", &s.srgb);
    }
    if (texMask.sprite) {
        dirty |= DrawSpriteSettings(ctx, state, absPath, s);
    }
    // .dds は既にブロック圧縮済みで再エンコード経路を持たないため、Compression はセクションごと出さない。
    if (texMask.compression) {
        dirty |= DrawCompressionSettings(s, texCategory);
    }
    if (texMask.mipmaps) {
        dirty |= DrawMipmapSettings(s, texMask);
    }
    if (texMask.flipGreen) {
        dirty |= DrawNormalMapSettings(s);
    }
    // サンプラー状態は .dds でも実行時に効くので、圧縮を出さない分類でも表示する。
    if (texMask.sampling) {
        dirty |= DrawSamplingSettings(s);
    }
    if (texMask.maxSize) {
        dirty |= DrawResolutionSettings(s);
    }
    // 法線・データマスクのアルファはチャンネルとして使うだけで、合成方式の概念がない。
    if (texMask.alpha) {
        dirty |= DrawAlphaSettings(s);
    }

    DrawTextureApplyBar(ctx, absPath, sourcePath, state.draft, dirty);
}

} // namespace fbzz::editor::inspector_import
