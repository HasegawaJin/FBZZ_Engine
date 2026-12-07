/// @file    AssetKindPreviewTests.cpp
/// @brief   Asset Browser が種別から決めるプレビュー・編集面・アイコンの選択を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// 拡張子の列挙を AssetKind への問い合わせに置き換えたので、置き換え前と同じ種別が同じ扱いになることを固定する。
#include <TestKit/TestKit.hpp>

#include <Editor/Asset/Browser/AssetKindPreview.hpp>
#include <Editor/Panels/AssetBrowser/AssetBrowserThumbnail.hpp>

namespace fbzz::tests {

/// @brief Text previews cover the parsed document kinds only.
TEST(AssetKindPreviewTest, TextPreviewCoversTheParsedDocumentKinds)
{
    for (const char* extension : { ".mat", ".prefab", ".vfx", ".terrain", ".curve", ".gradient" }) {
        EXPECT_TRUE(editor::assetpreview::IsTextPreviewKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
    for (const char* extension : { ".png", ".fbx", ".scene", ".tex", ".mesh" }) {
        EXPECT_FALSE(editor::assetpreview::IsTextPreviewKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
}

/// @brief The open-in-editor menu keeps the same document kinds it listed by extension.
TEST(AssetKindPreviewTest, OpenableDocumentsKeepTheSameKinds)
{
    for (const char* extension : { ".scene", ".prefab", ".vfx", ".fluid", ".animcontroller",
                                   ".behaviortree", ".synth", ".sequence" }) {
        EXPECT_TRUE(editor::assetpreview::IsOpenableDocumentKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
    for (const char* extension : { ".mat", ".anim", ".terrain", ".png", ".cs" }) {
        EXPECT_FALSE(editor::assetpreview::IsOpenableDocumentKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
}

/// @brief Type icons come from the kind, so every extension of one kind shares an icon.
TEST(AssetKindPreviewTest, TypeIconIsSharedByEveryExtensionOfAKind)
{
    using editor::assetthumbnail::TypeIcon;
    for (const asset::AssetKindEntry& entry : asset::ASSET_KIND_TABLE) {
        const auto extensions = asset::SupportedExtensions(entry.kind);
        for (const std::string_view extension : extensions) {
            EXPECT_EQ(TypeIcon(asset::ClassifyAssetExtension(extension)), TypeIcon(entry.kind)) << extension;
        }
    }
    EXPECT_EQ(TypeIcon(asset::AssetKind::Unknown), editor::assetthumbnail::Icon::NONE);
}

} // namespace fbzz::tests
