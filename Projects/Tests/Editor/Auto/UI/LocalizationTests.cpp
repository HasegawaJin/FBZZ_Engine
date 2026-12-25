/// @file    LocalizationTests.cpp
/// @brief   日本語の辞書と、訳したラベルの ID が満たす契約。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <Editor/UI/Localization.hpp>
#include <algorithm>
#include <set>
#include <string>
#include <string_view>

namespace fbzz::tests {
namespace {

struct Pair {
    const char* english; ///< 原文。
    const char* translated; ///< 訳文。
};

constexpr Pair JAPANESE[] = {
#include <UI/Localization_ja.inl>
};

/// @brief 書式文字列が受け取る引数の型を、並び順に取り出す。
/// @note 幅や精度は訳で変えてよい。型の並びが違うと、別の引数を読んで落ちる。
/// @note 「50% の範囲」のように、書式ではない文の % は数えない。
std::string FormatArguments(std::string_view text)
{
    constexpr std::string_view MODIFIERS = "-+0123456789.*";
    constexpr std::string_view LENGTHS = "hlzjt";
    constexpr std::string_view CONVERSIONS = "diuxXfFeEgGcsp";
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '%') {
            continue;
        }
        ++i;
        if (i < text.size() && text[i] == '%') {
            continue;
        }
        std::string argument;
        while (i < text.size() && MODIFIERS.find(text[i]) != std::string_view::npos) {
            argument += text[i] == '*' ? "*" : "";
            ++i;
        }
        while (i < text.size() && LENGTHS.find(text[i]) != std::string_view::npos) {
            argument += text[i++];
        }
        if (i < text.size() && CONVERSIONS.find(text[i]) != std::string_view::npos) {
            result += argument + text[i] + ' ';
        }
    }
    return result;
}

} /// @note namespace

class LocalizationTest : public testkit::Fixture {
protected:
    editor::loc::Language m_previous = editor::loc::Language::Japanese; ///< 試験前の表示言語。

    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_previous = editor::loc::GetLanguage();
        editor::loc::SetLanguage(editor::loc::Language::Japanese);
    }

    void TearDown() override
    {
        editor::loc::SetLanguage(m_previous);
        testkit::Fixture::TearDown();
    }
};

/// @brief Every entry has its own key, so no translation is hidden behind another one.
TEST_F(LocalizationTest, EveryEntryHasItsOwnKey)
{
    std::set<std::string_view> keys;
    for (const Pair& pair : JAPANESE) {
        EXPECT_TRUE(keys.insert(pair.english).second) << pair.english;
    }
}

/// @brief Translations take the same format arguments in the same order.
TEST_F(LocalizationTest, TranslationsTakeTheSameFormatArguments)
{
    for (const Pair& pair : JAPANESE) {
        // 空の訳は «英語のまま» の印。
        if (pair.translated[0] != '\0') {
            EXPECT_EQ(FormatArguments(pair.english), FormatArguments(pair.translated)) << pair.english;
        }
    }
}

/// @brief A label keeps the ID of its source text.
TEST_F(LocalizationTest, LabelKeepsTheIdOfItsSourceText)
{
    EXPECT_STREQ(editor::loc::Text("Save"), "保存");
    EXPECT_STREQ(editor::loc::Label("Save"), "保存###Save");
}

/// @brief A label with a hidden suffix uses the translation of its visible part.
TEST_F(LocalizationTest, SuffixedLabelUsesTheTranslationOfItsVisiblePart)
{
    EXPECT_STREQ(editor::loc::Label("Save##curve"), "保存###Save##curve");
    EXPECT_STREQ(editor::loc::Label("Save##gradient"), "保存###Save##gradient");
    EXPECT_STREQ(editor::loc::Label("Save##curve"), "保存###Save##curve");

    editor::loc::SetLanguage(editor::loc::Language::English);
    EXPECT_STREQ(editor::loc::Label("Save##curve"), "Save##curve");
}

/// @brief Only visible text without a translation is reported as missing.
TEST_F(LocalizationTest, ReportsOnlyVisibleTextWithoutATranslation)
{
    (void)editor::loc::Label("##hidden");
    (void)editor::loc::Label("Save##curve");
    (void)editor::loc::Text("");
    EXPECT_TRUE(editor::loc::MissingKeys().empty());

    EXPECT_STREQ(editor::loc::Label("Text without a translation##id"), "Text without a translation##id");
    EXPECT_EQ(editor::loc::MissingKeys().size(), 1u);
}

/// @brief Text built at run time is translated when possible and never listed as missing.
TEST_F(LocalizationTest, RuntimeTextIsNotReportedAsMissing)
{
    EXPECT_STREQ(editor::loc::RuntimeText("Save"), "保存");
    EXPECT_STREQ(editor::loc::RuntimeText("Rename Player to Enemy"), "Rename Player to Enemy");
    EXPECT_EQ(editor::loc::Find("Rename Player to Enemy"), nullptr);
    EXPECT_TRUE(editor::loc::MissingKeys().empty());
}

} /// @note namespace fbzz::tests
