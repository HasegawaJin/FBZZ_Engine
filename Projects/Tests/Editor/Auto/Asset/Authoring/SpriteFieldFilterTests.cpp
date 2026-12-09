/// @file    SpriteFieldFilterTests.cpp
/// @brief   どのアセット欄が Sprite サブアセット参照を受けるかを固定する。
/// @author  Hasegawa Jin
/// @date    2026-09-14
///
/// 受けられない欄がドロップだけ受理すると、Textures().Load が "::sprite::" を落として読むので
/// エラーにならずアトラス全面が出る。宣言はフィルター文字列の ".sprite" 1 か所きり
/// (規約は Docs/design/sprite-reference.md)。
#include <TestKit/TestKit.hpp>

#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Scene/Components/UI/UIButton.hpp>

#include <string_view>

namespace fbzz::tests {
namespace {

/// ".sprite" を除いた集合が一致するか。片方だけ画像形式が増えると、欄によって候補が変わる。
bool SameImageExtensions(std::string_view withSprites, std::string_view plain)
{
    constexpr std::string_view kMarker = ".sprite,";
    if (!withSprites.starts_with(kMarker)) {
        return false;
    }
    return withSprites.substr(kMarker.size()) == plain;
}

} // namespace

/// @brief Sprite filter carries the same image extensions.
TEST(SpriteFieldFilterTest, SpriteFilterCarriesTheSameImageExtensions)
{
    EXPECT_TRUE(SameImageExtensions(editor::widgets::kSpriteAssetFilter,
                                    editor::widgets::kTextureAssetFilter))
        << editor::widgets::kSpriteAssetFilter;
    // UI の状態別スプライト欄も «.sprite + 画像» の形で書く。
    EXPECT_TRUE(std::string_view(scene::kSpriteFieldExtensions).starts_with(".sprite,"));
}

} // namespace fbzz::tests
