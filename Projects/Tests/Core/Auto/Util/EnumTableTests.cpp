/// @file    EnumTableTests.cpp
/// @brief   EnumTable の保存名・表示名・読み込み専用の別名・UI 選択肢の列挙を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Core/Util/EnumTable.hpp>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {

enum class Sample { Alpha, Beta, Gamma, Hidden, Missing };

/// @brief 保存名と表示名が違う行、表示名を省いた行、UI に出さない行、別名を 1 つずつ持つ。
constexpr util::EnumTable<Sample, 4, 2> SAMPLE_TABLE{
    {{
        {Sample::Alpha,  "alpha",  "Alpha Label"},
        {Sample::Beta,   "beta"},
        {Sample::Gamma,  "gamma",  "Gamma Label"},
        {Sample::Hidden, "hidden", "", true},
    }},
    util::EnumNameCase::Sensitive,
    {{
        {"OldAlpha", Sample::Alpha},
        {"legacy_beta", Sample::Beta},
    }}};

/// @brief 大文字小文字を区別しない表。
constexpr util::EnumTable<Sample, 2> INSENSITIVE_TABLE{
    {{
        {Sample::Alpha, "alpha"},
        {Sample::Beta,  "Beta"},
    }},
    util::EnumNameCase::Insensitive};

} // namespace

/// @brief 全行で ToString → FromString が元の値に戻る。
TEST(EnumTableTest, SaveNameRoundTripsForEveryEntry)
{
    for (const auto& entry : SAMPLE_TABLE.Entries()) {
        const std::optional<std::string_view> name = SAMPLE_TABLE.TryToString(entry.value);
        ASSERT_TRUE(name.has_value());
        EXPECT_EQ(*name, entry.saveName);
        const std::optional<Sample> parsed = SAMPLE_TABLE.FromString(*name);
        ASSERT_TRUE(parsed.has_value());
        EXPECT_EQ(*parsed, entry.value);
    }
}

/// @brief 表にない値と文字列は std::nullopt / 指定した既定値になる。
TEST(EnumTableTest, UnknownValueAndNameUseFallback)
{
    EXPECT_FALSE(SAMPLE_TABLE.TryToString(Sample::Missing).has_value());
    EXPECT_EQ(SAMPLE_TABLE.ToString(Sample::Missing, "fallback"), "fallback");
    EXPECT_FALSE(SAMPLE_TABLE.FromString("nothing").has_value());
    EXPECT_EQ(SAMPLE_TABLE.FromStringOr("nothing", Sample::Gamma), Sample::Gamma);
    EXPECT_EQ(SAMPLE_TABLE.FromStringOr("beta", Sample::Gamma), Sample::Beta);
}

/// @brief 表示名は省略時に保存名と同じになる。
TEST(EnumTableTest, DisplayNameFallsBackToSaveName)
{
    EXPECT_EQ(SAMPLE_TABLE.ToDisplayName(Sample::Alpha, ""), "Alpha Label");
    EXPECT_EQ(SAMPLE_TABLE.ToDisplayName(Sample::Beta, ""), "beta");
    EXPECT_STREQ(SAMPLE_TABLE.ToDisplayCString(Sample::Gamma, "?"), "Gamma Label");
    EXPECT_STREQ(SAMPLE_TABLE.ToDisplayCString(Sample::Missing, "?"), "?");
    EXPECT_STREQ(SAMPLE_TABLE.ToCString(Sample::Alpha, "?"), "alpha");
}

/// @brief 別名は読み込みだけで受け付け、書き出しには使わない。
TEST(EnumTableTest, AliasIsAcceptedOnReadOnly)
{
    EXPECT_EQ(SAMPLE_TABLE.FromString("OldAlpha"), std::optional<Sample>(Sample::Alpha));
    EXPECT_EQ(SAMPLE_TABLE.FromString("legacy_beta"), std::optional<Sample>(Sample::Beta));
    EXPECT_EQ(SAMPLE_TABLE.ToString(Sample::Alpha, ""), "alpha");
    EXPECT_FALSE(SAMPLE_TABLE.FromString("oldalpha").has_value());
}

/// @brief 既定では大文字小文字を区別し、Insensitive の表だけが違いを無視する。
TEST(EnumTableTest, NameCaseModeControlsMatching)
{
    EXPECT_FALSE(SAMPLE_TABLE.FromString("ALPHA").has_value());
    EXPECT_EQ(INSENSITIVE_TABLE.FromString("ALPHA"), std::optional<Sample>(Sample::Alpha));
    EXPECT_EQ(INSENSITIVE_TABLE.FromString("beta"), std::optional<Sample>(Sample::Beta));
    EXPECT_EQ(INSENSITIVE_TABLE.ToString(Sample::Beta, ""), "Beta");
}

/// @brief UI の選択肢は表の順で、hiddenInUi の行を含めない。
TEST(EnumTableTest, UiEntriesSkipHiddenRows)
{
    std::vector<Sample> values;
    std::vector<std::string_view> labels;
    SAMPLE_TABLE.ForEachUiEntry([&](Sample value, std::string_view label) {
        values.push_back(value);
        labels.push_back(label);
    });
    ASSERT_EQ(values.size(), 3u);
    EXPECT_EQ(values[0], Sample::Alpha);
    EXPECT_EQ(values[2], Sample::Gamma);
    EXPECT_EQ(labels[1], "beta");
    EXPECT_EQ(SAMPLE_TABLE.UiCount(), 3u);
    EXPECT_EQ(SAMPLE_TABLE.Size(), 4u);
    EXPECT_EQ(SAMPLE_TABLE.FromString("hidden"), std::optional<Sample>(Sample::Hidden));
}

} // namespace fbzz::tests
