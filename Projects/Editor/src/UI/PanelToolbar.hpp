/// @file    PanelToolbar.hpp
/// @brief   ドック内の検索とツールバーの折り返し。
/// @author  Hasegawa Jin
/// @date    2026-11-23
#pragma once
#include <cstddef>
#include <Editor/UI/Appearance/EditorIcons.hpp>

namespace fbzz::editor::toolbar {

/// @note 幅はクリアボタンを含む。0 なら現在の列の残り幅を使う。
void SearchField(const char* id, const char* hint, char* buffer, std::size_t capacity, float width = 0.0f);
/// @brief ラベルだけのボタンの幅を求める。
/// @param[in] label ボタンのラベル。
/// @return ボタンの幅 [画素]。
[[nodiscard]] float ButtonWidth(const char* label);
/// @brief アイコン付きボタンの幅を求める。
/// @param[in] label ボタンのラベル。
/// @param[in] icon ラベルの前に置くアイコンのグリフ。
/// @return ボタンの幅 [画素]。
[[nodiscard]] float ButtonWidth(const char* label, const icons::detail::Glyph& icon);
/// @note ラベルが ImGui ID を決める。グリフの有無によってフォーカスやクリックの対象は変わらない。
bool IconButton(const char* label, const icons::detail::Glyph& icon);
/// @note 表示幅を切り替えても ID とキーボード操作は共通。狭い表示では説明をツールチップで読む。
struct Action {
    const char* label; ///< ボタンの ImGui ID にもなるラベル。
    const icons::detail::Glyph& icon; ///< 広い表示で使うアイコンのグリフ。
    const char* fallback; ///< グリフが無いときに表示する文字。
    const char* tooltip; ///< ツールチップの説明文。
    /// @brief 表示形態に応じたボタンの幅を求める。
    /// @param[in] compact true ならアイコンだけの狭い表示。
    /// @return ボタンの幅 [画素]。
    [[nodiscard]] float Width(bool compact) const;
    /// @brief ボタンを描き、押されたかを返す。
    /// @param[in] compact true ならアイコンだけの狭い表示。
    /// @return このフレームで押されたら true。
    bool Draw(bool compact) const;
};

/// @brief 次の要素が収まるなら同じ行に続け、収まらなければ折り返す。
/// @param[in] nextWidth 次の要素の幅 [画素]。
void SameLineIfFits(float nextWidth);

}
