/// @file    LineBreakingTests.cpp
/// @brief   日本語を含む文の改行が、幅と行頭・行末の規則を守ることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <Editor/UI/Widgets/LineBreaking.hpp>

#include <string>

namespace fbzz::tests {
namespace {

/// @brief 英数字を 1、日本語を 2 の幅として、columns に収まるように改行する。
std::string Break(const char* text, float columns)
{
    return editor::BreakLines(text, columns, [](unsigned int code) { return code < 0x80 ? 1.0f : 2.0f; });
}

} // namespace

/// @brief Japanese text fills the line instead of breaking only after punctuation.
TEST(LineBreakingTest, JapaneseBreaksBetweenCharacters)
{
    EXPECT_EQ(Break("動く方を、球に変えてください", 14.0f), "動く方を、球に\n変えてください");
}

/// @brief Punctuation and closing brackets never start a line, and opening brackets never end one.
TEST(LineBreakingTest, PunctuationStaysWithItsNeighbour)
{
    EXPECT_EQ(Break("設定です。", 8.0f), "設定で\nす。");
    EXPECT_EQ(Break("これは「表示」です", 8.0f), "これは\n「表示」\nです");
}

/// @brief Words made of letters stay in one piece, and the space stays on the line before the break.
TEST(LineBreakingTest, LatinWordsAreNotSplit)
{
    EXPECT_EQ(Break("save the scene", 9.0f), "save the \nscene");
    EXPECT_EQ(Break("物理は Play 中だけ", 10.0f), "物理は \nPlay 中だ\nけ");
}

/// @brief A word wider than the line is split, and line breaks in the text are kept.
TEST(LineBreakingTest, LongWordsAreSplitAndExistingBreaksAreKept)
{
    EXPECT_EQ(Break("abcdef", 4.0f), "abcd\nef");
    EXPECT_EQ(Break("ab\ncd", 4.0f), "ab\ncd");
    EXPECT_EQ(Break("", 4.0f), "");
}

} // namespace fbzz::tests
