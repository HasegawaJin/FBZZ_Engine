/// @file    ReflectionStandaloneTests.cpp
/// @brief   Script の完全型なしで Reflection.hpp を利用できることをコンパイル時に検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Reflection/Reflection.hpp>
#include <type_traits>
namespace fbzz::tests::reflection_standalone_detail {
template<class T, class = void> struct IsComplete : std::false_type {};
template<class T> struct IsComplete<T, std::void_t<decltype(sizeof(T))>> : std::true_type {};
static_assert(!IsComplete<scene::Script>::value);
}
