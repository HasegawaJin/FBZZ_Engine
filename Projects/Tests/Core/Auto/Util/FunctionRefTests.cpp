/// @file    FunctionRefTests.cpp
/// @brief   FunctionRef (借用のみの関数参照) の空判定・呼び出し・引数と戻り値・状態を持つラムダの扱いを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Core/Util/FunctionRef.hpp>
#include <functional>

namespace fbzz::tests {
namespace {

/// @brief FunctionRef を値で受けて呼ぶ。実際の利用 (引数として渡す) と同じ形。
int CallTwice(const util::FunctionRef<int(int)>& function, int value)
{
    return function(function(value));
}

/// @brief 空かどうかを判定する。
bool IsBound(const util::FunctionRef<void()>& function)
{
    return static_cast<bool>(function);
}

} // namespace

/// @brief 既定構築は空で、ラムダを渡すと空でなくなる。
TEST(FunctionRefTest, EmptyUntilBound)
{
    EXPECT_FALSE(IsBound({}));
    EXPECT_TRUE(IsBound([] {}));
}

/// @brief 引数と戻り値が通り、呼び出し側の変数を書き換えるラムダも借りて呼べる。
TEST(FunctionRefTest, InvokesWithArgumentsAndState)
{
    int calls = 0;
    const int result = CallTwice([&](int value) {
        ++calls;
        return value + 3;
    }, 1);
    EXPECT_EQ(result, 7);
    EXPECT_EQ(calls, 2);
}

/// @brief mutable ラムダ・関数ポインター・std::function の左辺値も借りられる。
TEST(FunctionRefTest, AcceptsMutableLambdaFunctionPointerAndStdFunction)
{
    int counter = 0;
    auto mutableLambda = [counter](int value) mutable { return value + ++counter; };
    EXPECT_EQ(CallTwice(mutableLambda, 0), 3);

    int (*pointer)(int) = [](int value) { return value * 2; };
    EXPECT_EQ(CallTwice(pointer, 3), 12);

    const std::function<int(int)> stdFunction = [](int value) { return value - 1; };
    EXPECT_EQ(CallTwice(stdFunction, 5), 3);
}

} // namespace fbzz::tests
