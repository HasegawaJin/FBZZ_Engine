/// @file    ReflectorFieldsTests.cpp
/// @brief   StrictEnumField・LabeledEnumField・BoundedUnsignedField が、ファイルと Inspector で意図どおりに値を扱うことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <iterator>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {

using ReflectorFieldsTest = testkit::EngineFixture;

enum class Color : uint8_t {
    RED = 0,
    GREEN = 1,
    BLUE = 2,
};

constexpr const char* COLOR_NAMES[] = {"red", "green", "blue"};

const char* ColorToText(Color value)
{
    return COLOR_NAMES[static_cast<size_t>(value)];
}

std::optional<Color> ColorFromText(std::string_view text)
{
    for (size_t i = 0; i < std::size(COLOR_NAMES); ++i) {
        if (text == COLOR_NAMES[i]) {
            return static_cast<Color>(i);
        }
    }
    return std::nullopt;
}

bool Contains(const std::vector<std::string>& list, const std::string& text)
{
    return std::find(list.begin(), list.end(), text) != list.end();
}

/// @brief Inspector を模したファイルでないリフレクタ。Enum と IntRange の呼び出しを記録する。
class DisplayProbe final : public scene::IReflector {
public:
    int enumCalls = 0; ///< Enum が呼ばれた回数。
    int rangeCalls = 0; ///< IntRange が呼ばれた回数。
    int rangeLow = 0; ///< IntRange へ渡された下限。
    int rangeHigh = 0; ///< IntRange へ渡された上限。
    int chooseIndex = -1; ///< 0 以上なら Enum が選択として返す添字。
    int chooseNumber = -1; ///< 0 以上なら IntRange が編集結果として返す値。

    void Field(const char*, float&) override {}
    void Field(const char*, int&) override {}
    void Field(const char*, bool&) override {}
    void Field(const char*, math::Vector2&) override {}
    void Field(const char*, math::Vector3&) override {}
    void Field(const char*, math::Vector4&) override {}
    void Field(const char*, std::string&) override {}
    void Field(const char*, math::Quaternion&) override {}
    void Enum(const char*, int& value, std::span<const char* const>) override
    {
        ++enumCalls;
        if (chooseIndex >= 0) {
            value = chooseIndex;
        }
    }
    void IntRange(const char*, int& value, int low, int high) override
    {
        ++rangeCalls;
        rangeLow = low;
        rangeHigh = high;
        if (chooseNumber >= 0) {
            value = chooseNumber;
        }
    }
};

} // namespace

/// @brief 既知の名前は列挙値へ戻り、未知の名前は値を変えずに記録される。
TEST_F(ReflectorFieldsTest, StrictEnumFieldReadsKnownNamesAndReportsUnknownNames)
{
    const auto known = toml::parse("color = 'blue'\n");
    ASSERT_TRUE(known);
    Color value = Color::RED;
    util::TomlReadReflector reader(known.table());
    reader.SetRecordTypeMismatches(true);
    util::StrictEnumField(reader, "color", value, ColorToText, ColorFromText);
    EXPECT_EQ(value, Color::BLUE);
    EXPECT_TRUE(reader.TypeMismatches().empty());

    const auto unknown = toml::parse("color = 'purple'\n");
    ASSERT_TRUE(unknown);
    value = Color::GREEN;
    util::TomlReadReflector strict(unknown.table());
    strict.SetRecordTypeMismatches(true);
    util::StrictEnumField(strict, "color", value, ColorToText, ColorFromText);
    EXPECT_EQ(value, Color::GREEN);
    ASSERT_EQ(strict.TypeMismatches().size(), 1u);
    EXPECT_TRUE(Contains(strict.TypeMismatches(), "color: unknown name 'purple'"));
}

/// @brief 欠損キーは値を変えず、文字列でない値は型違いだけが記録される。
TEST_F(ReflectorFieldsTest, StrictEnumFieldKeepsTheValueForMissingAndNonStringKeys)
{
    const auto missing = toml::parse("other = 1\n");
    ASSERT_TRUE(missing);
    Color value = Color::GREEN;
    util::TomlReadReflector absent(missing.table());
    absent.SetRecordTypeMismatches(true);
    util::StrictEnumField(absent, "color", value, ColorToText, ColorFromText);
    EXPECT_EQ(value, Color::GREEN);
    EXPECT_TRUE(absent.TypeMismatches().empty());

    const auto number = toml::parse("color = 3\n");
    ASSERT_TRUE(number);
    util::TomlReadReflector wrong(number.table());
    wrong.SetRecordTypeMismatches(true);
    util::StrictEnumField(wrong, "color", value, ColorToText, ColorFromText);
    EXPECT_EQ(value, Color::GREEN);
    ASSERT_EQ(wrong.TypeMismatches().size(), 1u);
    EXPECT_TRUE(Contains(wrong.TypeMismatches(), "color: expected string"));
}

/// @brief 書き出しは保存名の文字列になり、読み戻すと元の列挙値へ戻る。記録を切ると未知の名前は黙って無視される。
TEST_F(ReflectorFieldsTest, StrictEnumFieldRoundTripsAndStaysQuietWhenRecordingIsOff)
{
    toml::table table;
    util::TomlWriteReflector writer(table);
    Color source = Color::GREEN;
    util::StrictEnumField(writer, "color", source, ColorToText, ColorFromText);
    EXPECT_EQ(table["color"].value_or(std::string{}), "green");

    Color restored = Color::RED;
    util::TomlReadReflector reader(table);
    util::StrictEnumField(reader, "color", restored, ColorToText, ColorFromText);
    EXPECT_EQ(restored, Color::GREEN);

    const auto unknown = toml::parse("color = 'nope'\n");
    ASSERT_TRUE(unknown);
    util::TomlReadReflector quiet(unknown.table());
    util::StrictEnumField(quiet, "color", restored, ColorToText, ColorFromText);
    EXPECT_EQ(restored, Color::GREEN);
    EXPECT_TRUE(quiet.TypeMismatches().empty());
}

/// @brief 入れ子のスコープの中の未知の名前は、スコープ名つきで記録される。
TEST_F(ReflectorFieldsTest, StrictEnumFieldReportsUnknownNamesWithScopePath)
{
    const auto parsed = toml::parse("[inner]\ncolor = 'x'\n");
    ASSERT_TRUE(parsed);
    Color value = Color::RED;
    util::TomlReadReflector reader(parsed.table());
    reader.SetRecordTypeMismatches(true);
    {
        util::ObjectScope scope(reader, "inner");
        util::StrictEnumField(reader, "color", value, ColorToText, ColorFromText);
    }
    EXPECT_TRUE(Contains(reader.TypeMismatches(), "inner.color: unknown name 'x'"));
}

/// @brief LabeledEnumField はファイルではラベルの文字列を使い、未知の名前を報告する。
TEST_F(ReflectorFieldsTest, LabeledEnumFieldUsesLabelsInFilesAndReportsUnknownLabels)
{
    toml::table table;
    util::TomlWriteReflector writer(table);
    Color source = Color::BLUE;
    util::LabeledEnumField(writer, "color", source, COLOR_NAMES);
    EXPECT_EQ(table["color"].value_or(std::string{}), "blue");

    Color restored = Color::RED;
    util::TomlReadReflector reader(table);
    reader.SetRecordTypeMismatches(true);
    util::LabeledEnumField(reader, "color", restored, COLOR_NAMES);
    EXPECT_EQ(restored, Color::BLUE);
    EXPECT_TRUE(reader.TypeMismatches().empty());

    const auto unknown = toml::parse("color = 'cyan'\n");
    ASSERT_TRUE(unknown);
    util::TomlReadReflector strict(unknown.table());
    strict.SetRecordTypeMismatches(true);
    util::LabeledEnumField(strict, "color", restored, COLOR_NAMES);
    EXPECT_EQ(restored, Color::BLUE);
    EXPECT_TRUE(Contains(strict.TypeMismatches(), "color: unknown name 'cyan'"));
}

/// @brief ファイルでないリフレクタには Enum (コンボ) を使い、選択を列挙値へ反映する。
TEST_F(ReflectorFieldsTest, LabeledEnumFieldUsesTheComboForDisplayReflectors)
{
    DisplayProbe probe;
    EXPECT_FALSE(probe.IsFileSerializer());
    probe.chooseIndex = 2;
    Color value = Color::RED;
    util::LabeledEnumField(probe, "color", value, COLOR_NAMES);
    EXPECT_EQ(probe.enumCalls, 1);
    EXPECT_EQ(value, Color::BLUE);
}

/// @brief ファイルでは UInt32Field で負の値を型違いとして記録し、範囲は丸めない。
TEST_F(ReflectorFieldsTest, BoundedUnsignedFieldRecordsNegativeValuesInFiles)
{
    const auto parsed = toml::parse("size = -1\nlarge = 5000\n");
    ASSERT_TRUE(parsed);
    uint32_t size = 7;
    uint32_t large = 1;
    util::TomlReadReflector reader(parsed.table());
    reader.SetRecordTypeMismatches(true);
    util::BoundedUnsignedField(reader, "size", size, 1, 64);
    util::BoundedUnsignedField(reader, "large", large, 1, 64);
    EXPECT_EQ(size, 7u);
    EXPECT_EQ(large, 5000u);
    ASSERT_EQ(reader.TypeMismatches().size(), 1u);
    EXPECT_TRUE(Contains(reader.TypeMismatches(), "size: expected integer in uint32 range"));

    toml::table table;
    util::TomlWriteReflector writer(table);
    util::BoundedUnsignedField(writer, "size", large, 1, 64);
    EXPECT_EQ(table["size"].value<int64_t>(), 5000);
}

/// @brief ファイルでないリフレクタには範囲つきの IntRange を使い、範囲外の編集結果は採用しない。
TEST_F(ReflectorFieldsTest, BoundedUnsignedFieldUsesTheRangeForDisplayReflectors)
{
    DisplayProbe probe;
    uint32_t value = 4;
    probe.chooseNumber = 9;
    util::BoundedUnsignedField(probe, "size", value, 1, 16);
    EXPECT_EQ(probe.rangeCalls, 1);
    EXPECT_EQ(probe.rangeLow, 1);
    EXPECT_EQ(probe.rangeHigh, 16);
    EXPECT_EQ(value, 9u);
    probe.chooseNumber = 99;
    util::BoundedUnsignedField(probe, "size", value, 1, 16);
    EXPECT_EQ(value, 9u);
}

} // namespace fbzz::tests
