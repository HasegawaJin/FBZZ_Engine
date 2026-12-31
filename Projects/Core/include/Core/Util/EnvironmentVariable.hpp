/// @file    EnvironmentVariable.hpp
/// @brief   環境変数の読み取り口。
/// @author  Hasegawa Jin
/// @date    2026-12-31
#pragma once
#include <cstdlib>

namespace fbzz::util {

/// @brief 環境変数の値を読む。
/// @param[in] name 環境変数の名前。
/// @return 値の先頭。未設定なら nullptr。環境変数を書き換えるまで有効で、所有権は CRT が持つ。
/// @note std::getenv は標準の関数だが、MSVC は strcpy などと同じ C4996 (危険な関数) として警告する。
/// @note 警告をここだけで止め、文字列の範囲を壊しうる関数への C4996 は全体で効かせたままにする。
/// @see https://en.cppreference.com/w/cpp/utility/program/getenv std::getenv
[[nodiscard]] inline const char* ReadEnvironmentVariable(const char* name)
{
#pragma warning(push)
#pragma warning(disable : 4996)
    return std::getenv(name);
#pragma warning(pop)
}

} // namespace fbzz::util
