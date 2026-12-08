/// @file    AssetTypeFilterTests.cpp
/// @brief   Asset Browser の種別フィルターと、エンジンの拡張子表との整合。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Asset/Browser/AssetTypeFilter.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <TestKit/TestKit.hpp>
#include <algorithm>
#include <string>
#include <vector>

namespace fbzz::tests {

using editor::AssetTypeFilter;

/// @brief エンジンの種別ごとの拡張子表から、フィルターが拾う拡張子を過不足なく作る。
TEST(AssetTypeFilterTest, ExtensionsMatchSupportedExtensionsOfKinds)
{
    for (int type = 1; type < static_cast<int>(AssetTypeFilter::COUNT); ++type) {
        const auto filter = static_cast<AssetTypeFilter>(type);
        std::vector<std::string> expected;
        for (const asset::AssetKind kind : editor::KindsOfAssetTypeFilter(filter)) {
            for (const auto extension : asset::SupportedExtensions(kind)) {
                expected.emplace_back(extension);
            }
        }
        EXPECT_EQ(editor::ExtensionsForAssetTypeFilter(filter), expected) << editor::AssetTypeFilterLabel(filter);
    }
}

/// @brief All は絞り込みなしを表し、種別も拡張子も持たない。
TEST(AssetTypeFilterTest, AllHasNoKindsAndNoExtensions)
{
    EXPECT_TRUE(editor::KindsOfAssetTypeFilter(AssetTypeFilter::All).empty());
    EXPECT_TRUE(editor::ExtensionsForAssetTypeFilter(AssetTypeFilter::All).empty());
    EXPECT_TRUE(editor::ExtensionsForAssetTypeFilterMask(0).empty());
    EXPECT_STREQ(editor::AssetTypeFilterLabel(AssetTypeFilter::All), "All");
}

/// @brief マスクは有効なフィルターの拡張子を宣言順に連結する。
TEST(AssetTypeFilterTest, MaskConcatenatesEnabledFilters)
{
    const uint32_t mask = (1u << static_cast<int>(AssetTypeFilter::Scene))
        | (1u << static_cast<int>(AssetTypeFilter::Material));
    std::vector<std::string> expected = editor::ExtensionsForAssetTypeFilter(AssetTypeFilter::Scene);
    const auto material = editor::ExtensionsForAssetTypeFilter(AssetTypeFilter::Material);
    expected.insert(expected.end(), material.begin(), material.end());
    EXPECT_EQ(editor::ExtensionsForAssetTypeFilterMask(mask), expected);
}

/// @brief 種別の一致判定。All は常に真、それ以外は種別の並びに含まれるときだけ真。
TEST(AssetTypeFilterTest, MatchesByKind)
{
    EXPECT_TRUE(editor::MatchesAssetTypeFilter(AssetTypeFilter::All, asset::AssetKind::Scene, false, "Assets/a.scene"));
    EXPECT_TRUE(editor::MatchesAssetTypeFilter(AssetTypeFilter::Scene, asset::AssetKind::Scene, false, "Assets/a.scene"));
    EXPECT_FALSE(editor::MatchesAssetTypeFilter(AssetTypeFilter::Scene, asset::AssetKind::Material, false, "Assets/a.mat"));
    EXPECT_TRUE(editor::MatchesAssetTypeFilter(AssetTypeFilter::Texture, asset::AssetKind::Font, false, "Assets/a.ttf"));
}

/// @brief Instance Set は中身が Instance Set で、かつ Painted 配下ではないときだけ一致する。
TEST(AssetTypeFilterTest, InstanceSetRequiresContentAndExcludesPainted)
{
    EXPECT_TRUE(editor::MatchesAssetTypeFilter(
        AssetTypeFilter::InstanceSet, asset::AssetKind::DataAsset, true, "Assets/Scatter/a.dat"));
    EXPECT_FALSE(editor::MatchesAssetTypeFilter(
        AssetTypeFilter::InstanceSet, asset::AssetKind::DataAsset, false, "Assets/Scatter/a.dat"));
    EXPECT_FALSE(editor::MatchesAssetTypeFilter(
        AssetTypeFilter::InstanceSet, asset::AssetKind::DataAsset, true, "Assets/Terrain/Scatter/Painted/a.dat"));
}

} // namespace fbzz::tests
