/// @file    AddressSanitizerTests.cpp
/// @brief   メモリ破壊の検査 (asan preset) が、範囲外と解放後の読み書きを見つけて止めることを確認する。
/// @author  Hasegawa Jin
/// @date    2026-12-31
/// @see Docs/conventions/test.md
/// @note 検査が外れたビルドでは «何も見つからない» が «壊れていない» と同じに見える。わざと壊し、必ず見つかることを確かめる。
/// @note 検査の無いビルドでは本当にメモリを壊すので、FBZZ_ASAN=ON のときだけビルドする。
#include <TestKit/TestKit.hpp>

#include <Math/Geometry/Frustum.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace fbzz::tests {
namespace {

constexpr size_t ELEMENT_COUNT = 4;

/// @brief 確保した範囲のすぐ後ろへ書く。
void WritePastTheEnd()
{
    const auto values = std::make_unique<int[]>(ELEMENT_COUNT);
    volatile int* const pastTheEnd = values.get() + ELEMENT_COUNT;
    *pastTheEnd = 1;
}

/// @brief 解放した後のメモリを読む。
void ReadAfterRelease()
{
    auto values = std::make_unique<int[]>(ELEMENT_COUNT);
    const volatile int* const released = values.get();
    values.reset();
    static_cast<void>(*released);
}

/// @brief 確保済みでも、まだ要素の無い場所を添字で読む。
/// @note 報告の呼び出し履歴に名前が出ることを確かめるので、呼び出し元へ展開させない。
__declspec(noinline) void ReadReservedVectorElement()
{
    std::vector<int> values;
    values.reserve(ELEMENT_COUNT);
    values.push_back(0);
    const volatile size_t unusedIndex = values.size();
    static_cast<void>(static_cast<volatile int&>(values[unusedIndex]));
}

/// @brief 実際の個数より大きい数を渡し、FBZZMath.dll の中で範囲外を読ませる。
void ReadPastTheEndInsideEngineDll()
{
    const auto spheres = std::make_unique<math::Vector4[]>(ELEMENT_COUNT);
    std::vector<uint8_t> visible(ELEMENT_COUNT * 2);
    const math::Frustum frustum;
    frustum.IntersectsSpheres(std::span<const math::Vector4>(spheres.get(), visible.size()), visible);
}

} // namespace

/// @brief 範囲外への書き込みは、その場で止まる。
TEST(AddressSanitizerDeathTest, StopsAtAWritePastTheEnd)
{
    EXPECT_DEATH(WritePastTheEnd(), "heap-buffer-overflow");
}

/// @brief 解放した後の読み取りは、その場で止まる。
TEST(AddressSanitizerDeathTest, StopsAtAReadAfterRelease)
{
    EXPECT_DEATH(ReadAfterRelease(), "heap-use-after-free");
}

/// @brief vector が確保しただけで使っていない場所を読む添字も、呼び出し元の名前つきで止まる。
TEST(AddressSanitizerDeathTest, StopsAtAnIndexPastTheVectorSize)
{
    EXPECT_DEATH(ReadReservedVectorElement(), "ReadReservedVectorElement");
}

/// @brief テストの exe だけでなく、エンジンの DLL の中で起きた破壊も見つける。
TEST(AddressSanitizerDeathTest, StopsAtAnOverflowInsideAnEngineDll)
{
    EXPECT_DEATH(ReadPastTheEndInsideEngineDll(), "heap-buffer-overflow");
}

} // namespace fbzz::tests
