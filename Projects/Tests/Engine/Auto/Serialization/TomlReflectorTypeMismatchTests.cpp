/// @file    TomlReflectorTypeMismatchTests.cpp
/// @brief   TomlReadReflector が型違いのキーを記録し、DoubleField が倍精度で往復することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using TomlReflectorTypeMismatchTest = testkit::EngineFixture;

struct Row {
    int count = 3; ///< 整数のキー。
    std::string label = "x"; ///< 文字列のキー。
};

struct Doc {
    float ratio = 0.5f; ///< 浮動小数点のキー。
    bool flag = true; ///< 真偽値のキー。
    double time = 1.0; ///< 倍精度のキー。
    uint32_t mask = 7; ///< 符号なしのキー。
    Row inner; ///< 入れ子のテーブル。
    std::vector<Row> rows; ///< テーブルの配列。
};

void ReflectRow(scene::IReflector& r, Row& row)
{
    r.Field("count", row.count);
    r.Field("label", row.label);
}

void ReflectDoc(scene::IReflector& r, Doc& doc)
{
    r.Field("ratio", doc.ratio);
    r.Field("flag", doc.flag);
    r.DoubleField("time", doc.time);
    r.UInt32Field("mask", doc.mask);
    {
        util::ObjectScope scope(r, "inner");
        ReflectRow(r, doc.inner);
    }
    util::ObjectListField(r, "rows", doc.rows, ReflectRow);
}

bool Contains(const std::vector<std::string>& list, const std::string& text)
{
    return std::find(list.begin(), list.end(), text) != list.end();
}

} // namespace

/// @brief 型違いのキーが入れ子と配列の添字つきで一覧になり、値は従来どおり既定値のまま残る。
TEST_F(TomlReflectorTypeMismatchTest, RecordsMismatchedKeysWithPath)
{
    const auto parsed = toml::parse(
        "ratio = 'a'\nflag = 1\ntime = 'b'\nmask = -1\n"
        "[inner]\ncount = 1.5\nlabel = 2\n"
        "[[rows]]\ncount = 4\nlabel = 'ok'\n"
        "[[rows]]\ncount = 'bad'\n");
    ASSERT_TRUE(parsed);
    Doc doc;
    util::TomlReadReflector reader(parsed.table());
    reader.SetRecordTypeMismatches(true);
    ReflectDoc(reader, doc);

    const auto& errors = reader.TypeMismatches();
    EXPECT_TRUE(Contains(errors, "ratio: expected number"));
    EXPECT_TRUE(Contains(errors, "flag: expected boolean"));
    EXPECT_TRUE(Contains(errors, "time: expected number"));
    EXPECT_TRUE(Contains(errors, "mask: expected integer in uint32 range"));
    EXPECT_TRUE(Contains(errors, "inner.count: expected integer in int32 range"));
    EXPECT_TRUE(Contains(errors, "inner.label: expected string"));
    EXPECT_TRUE(Contains(errors, "rows[1].count: expected integer in int32 range"));
    EXPECT_EQ(errors.size(), 7u);
    EXPECT_FLOAT_EQ(doc.ratio, 0.5f);
    EXPECT_TRUE(doc.flag);
    EXPECT_EQ(doc.rows.size(), 2u);
    EXPECT_EQ(doc.rows[0].count, 4);
}

/// @brief 記録を有効にしなければ一覧は空のまま。正しい型では記録されない。
TEST_F(TomlReflectorTypeMismatchTest, NothingRecordedWhenDisabledOrValid)
{
    const auto bad = toml::parse("ratio = 'a'\n");
    ASSERT_TRUE(bad);
    Doc doc;
    util::TomlReadReflector quiet(bad.table());
    ReflectDoc(quiet, doc);
    EXPECT_TRUE(quiet.TypeMismatches().empty());

    const auto good = toml::parse("ratio = 2\ntime = 3\nmask = 5\n[inner]\ncount = 9\n");
    ASSERT_TRUE(good);
    util::TomlReadReflector strict(good.table());
    strict.SetRecordTypeMismatches(true);
    ReflectDoc(strict, doc);
    EXPECT_TRUE(strict.TypeMismatches().empty());
    EXPECT_FLOAT_EQ(doc.ratio, 2.0f);
}

/// @brief 配列の要素の型違いが添字つきで記録され、値は従来どおり既定値として読み込まれる。
TEST_F(TomlReflectorTypeMismatchTest, RecordsMismatchedListElementsWithIndex)
{
    const auto parsed = toml::parse(
        "names = ['a', 2, 'c']\nints = [1, 'x', 2.5]\nfloats = [1.5, 'y']\n"
        "flags = [true, 0]\nmasks = [1, -1]\nvectors = [[1, 2, 3], 4]\n"
        "[inner]\nnames = ['ok', false]\n");
    ASSERT_TRUE(parsed);
    std::vector<std::string> names;
    std::vector<int> ints;
    std::vector<float> floats;
    std::vector<bool> flags;
    std::vector<uint32_t> masks;
    std::vector<math::Vector3> vectors;
    std::vector<std::string> innerNames;
    util::TomlReadReflector reader(parsed.table());
    reader.SetRecordTypeMismatches(true);
    reader.ListField("names", names);
    reader.ListField("ints", ints);
    reader.ListField("floats", floats);
    reader.ListField("flags", flags);
    reader.UInt32ListField("masks", masks);
    reader.ListField("vectors", vectors);
    {
        util::ObjectScope scope(reader, "inner");
        reader.ListField("names", innerNames);
    }

    const auto& errors = reader.TypeMismatches();
    EXPECT_TRUE(Contains(errors, "names[1]: expected string"));
    EXPECT_TRUE(Contains(errors, "ints[1]: expected integer in int32 range"));
    EXPECT_TRUE(Contains(errors, "ints[2]: expected integer in int32 range"));
    EXPECT_TRUE(Contains(errors, "floats[1]: expected number"));
    EXPECT_TRUE(Contains(errors, "flags[1]: expected boolean"));
    EXPECT_TRUE(Contains(errors, "masks[1]: expected integer in uint32 range"));
    EXPECT_TRUE(Contains(errors, "vectors[1]: expected array"));
    EXPECT_TRUE(Contains(errors, "inner.names[1]: expected string"));
    EXPECT_EQ(errors.size(), 8u);
    ASSERT_EQ(names.size(), 3u);
    EXPECT_EQ(names[0], "a");
    EXPECT_EQ(names[1], "");
    EXPECT_EQ(names[2], "c");
}

/// @brief 要素の型が正しい配列は記録されず、記録を切っていれば不正な要素でも一覧は空のまま。
TEST_F(TomlReflectorTypeMismatchTest, ListElementsRecordNothingWhenValidOrDisabled)
{
    const auto good = toml::parse("names = ['a', 'b']\nints = [1, 2]\nfloats = [1, 2.5]\n");
    ASSERT_TRUE(good);
    std::vector<std::string> names;
    std::vector<int> ints;
    std::vector<float> floats;
    util::TomlReadReflector strict(good.table());
    strict.SetRecordTypeMismatches(true);
    strict.ListField("names", names);
    strict.ListField("ints", ints);
    strict.ListField("floats", floats);
    EXPECT_TRUE(strict.TypeMismatches().empty());
    EXPECT_EQ(names.size(), 2u);

    const auto bad = toml::parse("names = [1]\n");
    ASSERT_TRUE(bad);
    util::TomlReadReflector quiet(bad.table());
    quiet.ListField("names", names);
    EXPECT_TRUE(quiet.TypeMismatches().empty());
}

/// @brief DoubleField は float で表せない桁を保ったまま TOML を往復する。
TEST_F(TomlReflectorTypeMismatchTest, DoubleFieldKeepsPrecision)
{
    Doc source;
    source.time = 123456789.123456789;
    toml::table table;
    util::TomlWriteReflector writer(table);
    ReflectDoc(writer, source);
    ASSERT_TRUE(table["time"].is_floating_point());

    Doc restored;
    util::TomlReadReflector reader(table);
    ReflectDoc(reader, restored);
    EXPECT_DOUBLE_EQ(restored.time, source.time);
}

} // namespace fbzz::tests
