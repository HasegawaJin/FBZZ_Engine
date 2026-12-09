/// @file    UILayoutGroup.hpp
/// @brief   子 UI 要素の自動レイアウト設定と、中身に合わせて箱を縮めるフィッター。
/// @author  Hasegawa Jin
/// @date    2026-05-23
///
/// @note System が子 Transform を更新するため、ここには設定値だけを置く。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::scene {

/// @note 並べ方。Grid は「1 行に決まった数だけ詰めて折り返す」。
/// @note 余白・順序等は 3 種で共通なので、別コンポーネントにせず軸の選択肢として持つ。
enum class UILayoutAxis { Horizontal, Vertical, Grid };

/// @note 束や子をどこへ寄せるか。
/// @note 無いと子ごとに position を手で入れることになり、文字数が変わるたびに崩れる。
enum class UILayoutAlign { Start, Center, End };

/// @brief 子 UI 要素の自動レイアウト設定と、中身に合わせて箱を縮めるフィッター。
struct UILayoutGroup {
    UILayoutAxis axis    = UILayoutAxis::Horizontal; ///< 子要素を並べるレイアウトの主軸。
    float spacing        = 8.0f; ///< 子要素間の余白 (px)
    float spacingCross   = 8.0f; ///< Grid のときの行間。Horizontal / Vertical では spacing だけを使う。
    float paddingLeft    = 0.0f; ///< グループの左端から子要素までの内側余白。
    float paddingRight   = 0.0f; ///< グループの右端から子要素までの内側余白。
    float paddingTop     = 0.0f; ///< グループの上端から子要素までの内側余白。
    float paddingBottom  = 0.0f; ///< グループの下端から子要素までの内側余白。
    bool  reverseOrder   = false; ///< 右から左、または下から上へ並べる

    UILayoutAlign alignMain  = UILayoutAlign::Start; ///< 送り方向の揃え。コンテナに余りがあるとき、束をどちらへ寄せるか。
    UILayoutAlign alignCross = UILayoutAlign::Start; ///< 交差方向の揃え。各子を行 (列) の中でどこへ置くか。

    /// @note 余った幅 (高さ) を子へ配り、送り方向いっぱいに広げる。
    /// @note タブ等の等分配置で子の幅を手計算しなくて済むようにする。文字だけの要素は
    /// @note 実測が正なので対象外 (UIText 単体は広げない)。
    bool  expandChildren = false; ///< 主軸に余った領域を子要素のサイズへ配分するかどうか。
    bool  stretchCross   = false; ///< 交差方向のサイズをコンテナへ合わせる。横並びのボタンの高さを揃える等。

    math::Vector2 cellSize = { 0.0f, 0.0f }; ///< Grid の 1 マスの大きさ。0 の軸は子の実サイズを使う。
    int   gridColumns    = 0; ///< Grid で折り返すまでの個数。0 なら幅に入るだけ詰める。

    bool  enabled        = true; ///< 子要素の位置とサイズのレイアウトを更新するかどうか。

    bool overrideThemeSpacing = false; ///< 子の間隔にテーマの値の代わりにグループの設定を使うかどうか。
    bool overrideThemePadding = false; ///< 内側余白にテーマの値の代わりにグループの設定を使うかどうか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "UILayoutGroup"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled",      enabled);
        r.Field("overrideThemeSpacing", overrideThemeSpacing);
        r.Field("overrideThemePadding", overrideThemePadding);
        r.Tooltip("Keep local spacing/padding instead of the Canvas theme.");
        static constexpr const char* kAxisLabels[] = { "Horizontal", "Vertical", "Grid" };
        int axisInt = static_cast<int>(axis);
        r.Enum("axis", axisInt, kAxisLabels);
        axisInt = (axisInt < 0 || axisInt > 2) ? 0 : axisInt;
        axis = static_cast<UILayoutAxis>(axisInt);

        r.FloatRange("spacing", spacing, 0.0f, 1024.0f);
        r.FieldIf("spacingCross", spacingCross, axis == UILayoutAxis::Grid,
                  "Grid row spacing");
        r.FloatRange("paddingLeft", paddingLeft, 0.0f, 512.0f);
        r.FloatRange("paddingRight", paddingRight, 0.0f, 512.0f);
        r.FloatRange("paddingTop", paddingTop, 0.0f, 512.0f);
        r.FloatRange("paddingBottom", paddingBottom, 0.0f, 512.0f);
        r.Field("reverseOrder", reverseOrder);

        r.Group("Alignment");
        static constexpr const char* kAlignLabels[] = { "Start", "Center", "End" };
        int mainInt = static_cast<int>(alignMain);
        r.Enum("alignMain", mainInt, kAlignLabels);
        mainInt = (mainInt < 0 || mainInt > 2) ? 0 : mainInt;
        alignMain = static_cast<UILayoutAlign>(mainInt);
        r.Tooltip("Alignment along the flow direction. Which way to push the bundle when there is leftover space");
        int crossInt = static_cast<int>(alignCross);
        r.Enum("alignCross", crossInt, kAlignLabels);
        crossInt = (crossInt < 0 || crossInt > 2) ? 0 : crossInt;
        alignCross = static_cast<UILayoutAlign>(crossInt);
        r.Tooltip("Alignment along the cross direction. Where to place each child within its row (column)");

        r.Group("Sizing");
        r.Field("expandChildren", expandChildren);
        r.Tooltip("Distributes leftover space to the children and spreads them along the whole flow direction. Text-only elements are excluded");
        r.Field("stretchCross", stretchCross);
        r.Tooltip("Fits the cross-direction size to the container");
        r.FieldIf("cellSize", cellSize, axis == UILayoutAxis::Grid,
                  "Size of one Grid cell. An axis of 0 uses the child's actual size");
        r.FieldIf("gridColumns", gridColumns, axis == UILayoutAxis::Grid,
                  "Number of items before wrapping. 0 packs as many as fit in the width");
    }
};

/// @note フィットのしかた。
enum class UISizeFitMode {
    None,        ///< @note その軸は触らない
    PreferChild, ///< @note 子の外接矩形 + 余白に合わせる
};

/// @note 中身に合わせて自分の矩形を決める。UILayoutGroup (子を並べる) と向きが逆 —— こちらは自分を縮める。
/// @note 解く順は「文字の実測 → フィッター (帰りがけ) → レイアウト (行きがけ)」。同じコンポーネントに
/// @note すると向きが設定依存になり循環 (親が子を測り子が親に合わせる) を作りやすい。
struct UIContentSizeFitter {
    bool enabled = true; ///< 内容の大きさからこの要素のサイズを自動調整するかどうか。
    UISizeFitMode horizontalFit = UISizeFitMode::None; ///< 内容を参照して横幅を求めるときのフィット方式。
    UISizeFitMode verticalFit   = UISizeFitMode::PreferChild; ///< 内容を参照して高さを求めるときのフィット方式。
    math::Vector4 padding = { 0.0f, 0.0f, 0.0f, 0.0f }; ///< 子の外接矩形へ足す余白 (左, 上, 右, 下)。
    math::Vector2 minSize = { 0.0f, 0.0f }; ///< 縮みすぎ・伸びすぎの歯止め。0 で無制限。
    math::Vector2 maxSize = { 0.0f, 0.0f }; ///< 自動フィット時に許す幅と高さの上限。0 の軸は制限しない。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "UI Content Size Fitter"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        static constexpr const char* kFitLabels[] = { "None", "Prefer Child" };
        int h = static_cast<int>(horizontalFit);
        r.Enum("horizontalFit", h, kFitLabels);
        h = (h < 0 || h > 1) ? 0 : h;
        horizontalFit = static_cast<UISizeFitMode>(h);
        int v = static_cast<int>(verticalFit);
        r.Enum("verticalFit", v, kFitLabels);
        v = (v < 0 || v > 1) ? 0 : v;
        verticalFit = static_cast<UISizeFitMode>(v);
        r.Field("padding", padding);
        r.Tooltip("Margin added to the children's bounding rectangle (left, top, right, bottom)");
        r.Field("minSize", minSize);
        r.Field("maxSize", maxSize);
        r.Tooltip("0 means unlimited");
    }
};

}
