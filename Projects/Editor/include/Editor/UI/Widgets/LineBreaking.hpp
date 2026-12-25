/// @file    LineBreaking.hpp
/// @brief   日本語を含む文を、幅に合わせて改行する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
/// @note ImGui の折り返しは空白と句読点でしか区切らない。日本語は句読点から句読点までが 1 つの長い単語になり、行の右側が大きく空く。
#pragma once
#include <functional>
#include <string>
#include <string_view>

namespace fbzz::editor {

/// @brief 幅に収まるように、文へ改行を入れる。
/// @param[in] text UTF-8 の文。中の改行はそのまま残す。
/// @param[in] width 1 行の幅 [px]。
/// @param[in] advance 文字の幅 [px] を返す。引数は Unicode の番号。
/// @return 改行を入れた文。1 文字も入らない幅でも、1 行に 1 文字は置く。
/// @note 日本語は文字の間で区切る。句読点や閉じ括弧を行の頭に、開き括弧を行の終わりに置かない。英数字の単語の途中では区切らない。
[[nodiscard]] std::string BreakLines(std::string_view text, float width, const std::function<float(unsigned int)>& advance);

} // namespace fbzz::editor
