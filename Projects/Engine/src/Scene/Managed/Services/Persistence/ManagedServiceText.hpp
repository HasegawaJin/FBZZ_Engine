/// @file    ManagedServiceText.hpp
/// @brief   Managed service の文字列引数が空でなく NUL を含まないことの判定 (Material と Store が共有する)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <string_view>
namespace fbzz::scene::managed_detail {
/// @brief 文字列引数が空でなく、NUL を含まないかを返す。
/// @param[in] text 判定する文字列。
/// @return 使える文字列なら true。
inline bool Text(std::string_view text)
{
    return !text.empty() && text.find('\0') == std::string_view::npos;
}
} // namespace fbzz::scene::managed_detail
