/// @file    SharedArrayTests.cpp
/// @brief   SharedArray が中身を共有し、書き換えた側だけが分かれることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-25
#include <TestKit/TestKit.hpp>
#include <Graphics/RHI/Geometry/SharedArray.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {
using Numbers = renderer::SharedArray<std::uint32_t>;
using Values = std::vector<std::uint32_t>;
class SharedArrayTest : public testkit::Fixture {};
} // namespace

/// @brief 複製は同じ中身を読み続け、書き換えた側だけが自分の写しへ移る。
TEST_F(SharedArrayTest, CopiesShareTheContentUntilOneOfThemIsEdited)
{
    Numbers original = { 1, 2, 3 };
    const Numbers copy = original;
    EXPECT_EQ(copy.data(), original.data());

    original.Edit()[1] = 20;

    EXPECT_NE(copy.data(), original.data());
    EXPECT_EQ(original, (Values{ 1, 20, 3 }));
    EXPECT_EQ(copy, (Values{ 1, 2, 3 }));

    // もう誰とも共有していないので、続けて書き換えても写しは作らない。
    const auto* const own = original.data();
    original.Edit()[0] = 10;
    EXPECT_EQ(original.data(), own);
    EXPECT_EQ(original, (Values{ 10, 20, 3 }));
}

/// @brief 渡した中身は、元の配列を書き換えても捨てても、渡したときのまま読める。
TEST_F(SharedArrayTest, HandedOutContentOutlivesEditsAndTheArrayItself)
{
    auto numbers = std::make_unique<Numbers>(Values{ 4, 5, 6 });
    const std::shared_ptr<const void> content = numbers->Content();
    ASSERT_NE(content, nullptr);
    EXPECT_EQ(content.get(), numbers->data());

    numbers->Edit().assign({ 7, 8, 9, 10 });
    EXPECT_EQ(*numbers, (Values{ 7, 8, 9, 10 }));
    numbers.reset();

    const auto* const kept = static_cast<const std::uint32_t*>(content.get());
    EXPECT_EQ(Values(kept, kept + 3), (Values{ 4, 5, 6 }));
}

/// @brief 組み立てたベクターは、写さずにそのまま中身になる。
TEST_F(SharedArrayTest, TakesOverAMovedVectorWithoutCopying)
{
    Values built = { 1, 2, 3, 4 };
    const auto* const address = built.data();

    const Numbers numbers = std::move(built);

    EXPECT_EQ(numbers.data(), address);
    EXPECT_EQ(numbers.size(), 4u);
}

/// @brief 何も入れていない配列は空のベクターとして読め、渡せる中身を持たない。
TEST_F(SharedArrayTest, EmptyArraysReadAsEmptyVectorsAndHandOutNothing)
{
    Numbers numbers;
    EXPECT_TRUE(numbers.empty());
    EXPECT_EQ(numbers.size(), 0u);
    EXPECT_EQ(numbers.begin(), numbers.end());
    EXPECT_TRUE(numbers.Values().empty());
    EXPECT_EQ(numbers.Content(), nullptr);
    EXPECT_EQ(numbers, Numbers(Values{}));

    // 中身を入れてから空にした配列も、同じように扱う。
    numbers.Edit().push_back(3);
    EXPECT_EQ(numbers, (Values{ 3 }));
    numbers.Edit().clear();
    EXPECT_TRUE(numbers.empty());
    EXPECT_EQ(numbers.Content(), nullptr);
    numbers = {};
    EXPECT_EQ(numbers, Numbers());
}

/// @brief std::vector と同じように、範囲・添字・span・const 参照で読める。
TEST_F(SharedArrayTest, ReadsLikeAVector)
{
    const Numbers numbers = { 5, 6, 7 };
    const std::span<const std::uint32_t> view = numbers;
    const Values& values = numbers;
    std::uint32_t sum = 0;
    for (const auto value : numbers) {
        sum += value;
    }

    EXPECT_EQ(sum, 18u);
    EXPECT_EQ(numbers[1], 6u);
    EXPECT_EQ(numbers.front(), 5u);
    EXPECT_EQ(numbers.back(), 7u);
    EXPECT_EQ(view.data(), numbers.data());
    EXPECT_EQ(view.size(), 3u);
    EXPECT_EQ(values.data(), numbers.data());
}

} // namespace fbzz::tests
