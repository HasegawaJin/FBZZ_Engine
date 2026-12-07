/// @file    UITheme.cpp
/// @brief   コンポーネントの明示的なローカル上書きを優先して UI テーマを適用する。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#include <Engine/Scene/UI/UITheme.hpp>
#include <Engine/Asset/UI/UIThemeAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Graphics/Renderer/Text/FontAtlas.hpp>
#include <Engine/Scene/Components/UI/UIButton.hpp>
#include <Engine/Scene/Components/UI/UIImage.hpp>
#include <Engine/Scene/Components/UI/UIText.hpp>
#include <Engine/Scene/Components/UI/UILayoutGroup.hpp>

namespace fbzz::scene {

std::string ResolveUIFontBasePath(const std::string& reference)
{
    if (reference.empty()) {
        return {};
    }
    const std::string extension = ".fnt";
    if (reference.starts_with("guid:") || reference.ends_with(extension)
        || renderer::FontAtlas::IsDynamicFontPath(reference)) {
        std::string resolved = asset::AssetManager::ResolveAssetPath(reference);
        if (resolved.ends_with(extension)) {
            resolved.resize(resolved.size() - extension.size());
        }
        return resolved;
    }
    std::string resolved = asset::AssetManager::ResolveAssetPath(reference + extension);
    if (resolved.ends_with(extension)) {
        return resolved.substr(0, resolved.size() - extension.size());
    }
    return reference;
}

void ApplyUIThemeToText(const asset::UIThemeStyle& style, UIText& workingCopy)
{
    if (!workingCopy.overrideThemeColor) {
        workingCopy.color = style.textColor;
    }
    if (!workingCopy.overrideThemeFont) {
        workingCopy.fontPath = style.fontPath;
    }
    if (!workingCopy.overrideThemeTypography) {
        workingCopy.fontSize = style.fontSize;
        workingCopy.letterSpacing = style.letterSpacing;
        workingCopy.lineSpacing = style.lineSpacing;
    }
}

void ApplyUIThemeToLayout(const asset::UIThemeStyle& style, UILayoutGroup& workingCopy)
{
    if (!workingCopy.overrideThemeSpacing) {
        workingCopy.spacing = style.spacing;
        workingCopy.spacingCross = style.spacingCross;
    }
    if (!workingCopy.overrideThemePadding) {
        workingCopy.paddingLeft = style.padding.x;
        workingCopy.paddingTop = style.padding.y;
        workingCopy.paddingRight = style.padding.z;
        workingCopy.paddingBottom = style.padding.w;
    }
}

math::Vector4 ResolveUIImageColor(const UIImage& image, const asset::UIThemeStyle* style)
{
    return style && !image.overrideThemeColor ? style->imageColor : image.color;
}

math::Vector4 ResolveUIButtonImageColor(const math::Vector4& imageColor,
    const UIButton& button, const asset::UIThemeStyle* style, bool focused)
{
    if (style && !button.overrideThemeColors) {
        const math::Vector4& tint = !button.enabled || !button.isInteractable ? style->buttonDisabledColor
            : button.state == UIButtonState::PRESSED ? style->buttonPressedColor
            : focused ? style->buttonFocusColor
            : button.state == UIButtonState::HOVERED ? style->buttonHoverColor : style->buttonNormalColor;
        return {imageColor.x * tint.x, imageColor.y * tint.y,
            imageColor.z * tint.z, imageColor.w * tint.w};
    }
    const math::Vector4& tint = !button.enabled || !button.isInteractable ? button.disabledColor
        : button.state == UIButtonState::PRESSED ? button.pressedColor
        : button.state == UIButtonState::HOVERED ? button.hoverColor : button.normalColor;
    constexpr float MIN_COLOR_CHANNEL = 1.0e-5f;
    const auto relativeChannel = [=](float image, float normal, float target) {
        return normal > MIN_COLOR_CHANNEL ? image * (target / normal) : target;
    };
    return {relativeChannel(imageColor.x, button.normalColor.x, tint.x),
        relativeChannel(imageColor.y, button.normalColor.y, tint.y),
        relativeChannel(imageColor.z, button.normalColor.z, tint.z),
        relativeChannel(imageColor.w, button.normalColor.w, tint.w)};
}

}
