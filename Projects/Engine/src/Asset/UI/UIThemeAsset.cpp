/// @file    UIThemeAsset.cpp
/// @brief   ゲーム UI で共有するテーマの反射、登録、値の解決。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#include <Engine/Asset/UI/UIThemeAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Data/DataAssetFactory.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Core/Util/StringUtils.hpp>
#include <cmath>
#include <string_view>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::asset {
namespace {

/// @note フォント選択欄はアトラスのベースパスを返す。対応する .fnt が登録されている場合だけ GUID へ変換する。
std::string EncodeFontReference(const std::string& reference)
{
    const std::string encoded = EncodeGuidRef(reference);
    if (reference.empty() || AssetDatabase::IsGuidRef(encoded)) {
        return encoded;
    }
    const asset::AssetKind referenceKind = asset::ClassifyAssetPath(reference);
    if (referenceKind == asset::AssetKind::BitmapFont || referenceKind == asset::AssetKind::Font) {
        return encoded;
    }
    const std::string atlas = EncodeGuidRef(reference + ".fnt");
    return AssetDatabase::IsGuidRef(atlas) ? atlas : encoded;
}

} // namespace

void UIThemeAsset::Reflect(scene::IReflector& reflector)
{
    reflector.Group("Game UI Colors");
    reflector.ColorField("imageColor", style.imageColor);
    reflector.ColorField("textColor", style.textColor);
    reflector.Group("Button States");
    reflector.ColorField("buttonNormalColor", style.buttonNormalColor);
    reflector.ColorField("buttonHoverColor", style.buttonHoverColor);
    reflector.ColorField("buttonPressedColor", style.buttonPressedColor);
    reflector.ColorField("buttonDisabledColor", style.buttonDisabledColor);
    reflector.ColorField("buttonFocusColor", style.buttonFocusColor);
    reflector.Group("Text");
    std::string fontPath = EncodeFontReference(style.fontPath);
    reflector.FileField("fontPath", fontPath, ".fnt,.ttf,.ttc,.otf",
        "Font GUID, font file, or legacy atlas base path. Empty uses the project default font.");
    // 汎用の DataAsset 保存は反射で公開する文字列を直接書く。名前変更に追従するため、ここで登録済みフォントを GUID へ変換する。
    style.fontPath = EncodeFontReference(fontPath);
    reflector.FloatRange("fontSize", style.fontSize, 1.0f, 512.0f);
    reflector.FloatRange("letterSpacing", style.letterSpacing, 0.0f, 128.0f);
    reflector.FloatRange("lineSpacing", style.lineSpacing, 0.1f, 4.0f);
    reflector.Group("Layout Group");
    reflector.FloatRange("spacing", style.spacing, 0.0f, 1024.0f);
    reflector.FloatRange("spacingCross", style.spacingCross, 0.0f, 1024.0f);
    reflector.Field("padding", style.padding);
    reflector.Tooltip("Left, top, right, bottom padding in Canvas pixels (0..512 each).");
}

bool IsUIThemeStyleValid(const UIThemeStyle& style)
{
    const auto inRange = [](float value, float minimum, float maximum) {
        return std::isfinite(value) && value >= minimum && value <= maximum;
    };
    const auto colorValid = [&](const math::Vector4& color) {
        return inRange(color.x, 0.0f, 1.0f) && inRange(color.y, 0.0f, 1.0f)
            && inRange(color.z, 0.0f, 1.0f) && inRange(color.w, 0.0f, 1.0f);
    };
    return colorValid(style.imageColor) && colorValid(style.textColor)
        && colorValid(style.buttonNormalColor) && colorValid(style.buttonHoverColor)
        && colorValid(style.buttonPressedColor) && colorValid(style.buttonDisabledColor)
        && colorValid(style.buttonFocusColor)
        && inRange(style.fontSize, 1.0f, 512.0f)
        && inRange(style.letterSpacing, 0.0f, 128.0f)
        && inRange(style.lineSpacing, 0.1f, 4.0f)
        && inRange(style.spacing, 0.0f, 1024.0f)
        && inRange(style.spacingCross, 0.0f, 1024.0f)
        && inRange(style.padding.x, 0.0f, 512.0f) && inRange(style.padding.y, 0.0f, 512.0f)
        && inRange(style.padding.z, 0.0f, 512.0f) && inRange(style.padding.w, 0.0f, 512.0f);
}

bool ResolveUIThemeStyle(const std::string& reference, UIThemeStyle& out)
{
    if (reference.empty()) {
        return false;
    }
    const std::string absolute = AssetManager::ResolveAssetPath(reference);
    // 再読込に失敗すると最後に正常だった値がレジストリに残る。ファイルが削除済みの場合はインラインの代替値を選ぶ。
    if (absolute.empty() || !util::FileSystem::Exists(absolute)) {
        return false;
    }
    const auto* theme = TryAsExactDataAsset<UIThemeAsset>(DataAssetRegistry::Resolve(reference));
    if (!theme || !IsUIThemeStyleValid(theme->style)) {
        return false;
    }
    out = theme->style;
    return true;
}

} // namespace fbzz::asset

FBZZ_REGISTER_BUILTIN_DATA_ASSET(::fbzz::asset::UIThemeAsset);
