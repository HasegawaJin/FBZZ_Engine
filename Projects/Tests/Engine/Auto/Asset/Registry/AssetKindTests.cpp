/// @file    AssetKindTests.cpp
/// @brief   ClassifyAssetPath と、種別ごとの拡張子の正本表 (ASSET_KIND_TABLE) の契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// アセット種別の判定は Editor 全体がこの 1 か所に頼る。表の取りこぼしや重複は、
/// 「一覧では出るのに Inspector だけ出ない」のような箇所ごとの食い違いとして無言で現れるため、表そのものを検査する。
#include <TestKit/TestKit.hpp>

#include <Engine/Asset/Registry/AssetKind.hpp>

#include <cstddef>
#include <set>
#include <string>
#include <string_view>

namespace fbzz::tests {

namespace {

/// @brief 拡張子の大文字版を返す。大小文字を区別しないことの検査に使う。
std::string UpperCopy(std::string_view text)
{
    std::string result(text);
    for (char& c : result) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return result;
}

} // namespace

/// @brief Every supported extension maps back to the kind that lists it.
TEST(AssetKindTest, EveryListedExtensionMapsBackToItsKind)
{
    for (const asset::AssetKindEntry& entry : asset::ASSET_KIND_TABLE) {
        const auto extensions = asset::SupportedExtensions(entry.kind);
        ASSERT_FALSE(extensions.empty()) << entry.name;
        for (const std::string_view extension : extensions) {
            EXPECT_EQ(asset::ClassifyAssetExtension(extension), entry.kind) << extension;
            EXPECT_EQ(asset::ClassifyAssetPath("Assets/Folder/file" + std::string(extension)), entry.kind) << extension;
        }
    }
}

/// @brief One extension belongs to exactly one kind, and every kind has a table row.
TEST(AssetKindTest, ExtensionsAreUniqueAndEveryKindHasARow)
{
    std::set<std::string> seen;
    std::set<asset::AssetKind> kinds;
    for (const asset::AssetKindEntry& entry : asset::ASSET_KIND_TABLE) {
        EXPECT_NE(entry.kind, asset::AssetKind::Unknown) << entry.name;
        EXPECT_TRUE(kinds.insert(entry.kind).second) << "kind listed twice: " << entry.name;
        for (const std::string_view extension : asset::SupportedExtensions(entry.kind)) {
            EXPECT_EQ(extension.front(), '.') << extension;
            EXPECT_TRUE(seen.insert(std::string(extension)).second) << "extension listed twice: " << extension;
        }
    }
    EXPECT_EQ(kinds.size() + 1, static_cast<std::size_t>(asset::AssetKind::COUNT));
}

/// @brief Classification ignores ASCII case, as the call sites it replaced lowered extensions first.
TEST(AssetKindTest, ClassificationIgnoresAsciiCase)
{
    for (const asset::AssetKindEntry& entry : asset::ASSET_KIND_TABLE) {
        for (const std::string_view extension : asset::SupportedExtensions(entry.kind)) {
            EXPECT_EQ(asset::ClassifyAssetExtension(UpperCopy(extension)), entry.kind) << extension;
        }
    }
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/Models/Hero.FBX"), asset::AssetKind::Model);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/Textures/Wall.PnG"), asset::AssetKind::Texture);
}

/// @brief Unknown or malformed names give the unknown kind.
TEST(AssetKindTest, UnknownAndMalformedPathsGiveUnknown)
{
    EXPECT_EQ(asset::ClassifyAssetPath(""), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/README"), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/file.unknownext"), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/file."), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetExtension(""), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetExtension("png"), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetExtension("."), asset::AssetKind::Unknown);
    EXPECT_TRUE(asset::SupportedExtensions(asset::AssetKind::Unknown).empty());
}

/// @brief A dot in a folder name or a dot-only file name is not an extension (same as std::filesystem::path).
TEST(AssetKindTest, DotsOutsideTheFileNameAreNotExtensions)
{
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/pack.png/README"), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets\\pack.png\\README"), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/.mat"), asset::AssetKind::Unknown);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets\\Models\\Hero.fbx"), asset::AssetKind::Model);
}

/// @brief Only the last extension counts, so a sidecar of a texture is a sidecar.
TEST(AssetKindTest, OnlyTheLastExtensionCounts)
{
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/Wall.png.meta"), asset::AssetKind::Meta);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/Hero.fbx.meta"), asset::AssetKind::Meta);
    EXPECT_EQ(asset::ClassifyAssetPath("Assets/a.b.c.scene"), asset::AssetKind::Scene);
}

/// @brief Kind queries encode the narrower and wider sets the call sites used to spell as extension lists.
TEST(AssetKindTest, KindQueriesMatchTheSetsTheyReplaced)
{
    // 画像の原本: 通常画像・圧縮テクスチャ・HDR。アイコンは含まない。
    for (const char* extension : { ".png", ".jpg", ".jpeg", ".tga", ".dds", ".hdr", ".exr", ".bmp" }) {
        EXPECT_TRUE(asset::IsImageSourceKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
    EXPECT_FALSE(asset::IsImageSourceKind(asset::ClassifyAssetExtension(".ico")));

    // .meta でインポート設定を持つ画像: .dds は GPU 直読みなので含まない。
    for (const char* extension : { ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".hdr", ".exr" }) {
        EXPECT_TRUE(asset::IsImportableImageKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
    EXPECT_FALSE(asset::IsImportableImageKind(asset::ClassifyAssetExtension(".dds")));

    // サムネイルに直接読める画像: アイコンを含み、HDR は含まない。
    for (const char* extension : { ".png", ".jpg", ".jpeg", ".bmp", ".tga", ".ico", ".dds" }) {
        EXPECT_TRUE(asset::IsPreviewableTextureKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
    EXPECT_FALSE(asset::IsPreviewableTextureKind(asset::ClassifyAssetExtension(".hdr")));

    for (const char* extension : { ".fbx", ".obj", ".gltf", ".glb", ".mesh" }) {
        EXPECT_TRUE(asset::IsMeshLikeKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
    EXPECT_FALSE(asset::IsMeshLikeKind(asset::ClassifyAssetExtension(".fzasset")));

    for (const char* extension : { ".fzdata", ".terrainpaint", ".meshinstances" }) {
        EXPECT_TRUE(asset::IsInstanceSetCandidateKind(asset::ClassifyAssetExtension(extension))) << extension;
    }
    EXPECT_FALSE(asset::IsInstanceSetCandidateKind(asset::ClassifyAssetExtension(".terrain")));
}

/// @brief The model source extensions agree with the older IsModelSourcePath list.
TEST(AssetKindTest, ModelKindListsTheModelSourceExtensions)
{
    const auto extensions = asset::SupportedExtensions(asset::AssetKind::Model);
    ASSERT_EQ(extensions.size(), 4u);
    EXPECT_EQ(extensions[0], ".fbx");
    EXPECT_EQ(extensions[1], ".obj");
    EXPECT_EQ(extensions[2], ".gltf");
    EXPECT_EQ(extensions[3], ".glb");
}

} // namespace fbzz::tests
