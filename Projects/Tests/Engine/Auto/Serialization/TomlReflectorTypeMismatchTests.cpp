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
