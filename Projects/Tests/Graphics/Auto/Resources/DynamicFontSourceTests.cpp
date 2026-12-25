/// @file    DynamicFontSourceTests.cpp
/// @brief   動的フォントの字詰め量が、繰り返しの照会とフォントの読み直しで正しく保たれることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Graphics/RHI/Text/DynamicFontSource.hpp>
#include <array>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {

/// @brief TrueType の表 1 つ。
struct FontTable {
    std::string_view tag;  ///< 4 文字の表名。
    std::vector<int> data; ///< 表の内容。16 bit 値の並び。
};

void AppendWords(std::vector<char>& bytes, const std::vector<int>& words)
{
    for (const int word : words) {
        bytes.push_back(static_cast<char>((word >> 8) & 0xff));
        bytes.push_back(static_cast<char>(word & 0xff));
    }
}

/// @brief "A" の後に "B" が続くときだけ字詰めする、最小の TrueType フォントを組み立てる。1 em は 1000 フォント単位。
/// @param[in] kerning "A" と "B" の間の字詰め量 (フォント単位)。
/// @see https://learn.microsoft.com/en-us/typography/opentype/spec/kern kern table
std::vector<char> BuildKerningFont(int kerning)
{
    constexpr int HEADER_BYTES = 12;
    constexpr int RECORD_BYTES = 16;
    const std::array tables{
        FontTable{"cmap", {0, 1, 3, 1, 0, 12, 6, 14, 0, 'A', 2, 1, 2}},
        FontTable{"glyf", {0}},
        FontTable{"head", {1, 0, 1, 0, 0, 0, 0, 0, 0, 1000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
        FontTable{"hhea", {1, 0, 800, -200, 0, 700, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3}},
        FontTable{"hmtx", {600, 0, 700, 0, 700, 0}},
        FontTable{"kern", {0, 1, 0, 20, 1, 1, 0, 0, 0, 1, 2, kerning}},
        FontTable{"loca", {0, 0, 0, 0}},
        FontTable{"maxp", {1, 0, 3}},
    };

    std::vector<char> bytes;
    AppendWords(bytes, {1, 0, static_cast<int>(tables.size()), 0, 0, 0});
    int offset = HEADER_BYTES + RECORD_BYTES * static_cast<int>(tables.size());
    for (const FontTable& table : tables) {
        const int byteCount = static_cast<int>(table.data.size() * sizeof(std::uint16_t));
        bytes.insert(bytes.end(), table.tag.begin(), table.tag.end());
        AppendWords(bytes, {0, 0, 0, offset, 0, byteCount});
        offset += byteCount;
    }
    for (const FontTable& table : tables) {
        AppendWords(bytes, table.data);
    }
    return bytes;
}

class DynamicFontSourceTest : public testkit::Fixture {
protected:
    /// @brief 字詰め量を指定したフォントをファイルへ書く。
    /// @return 書いたファイルのパス。
    std::string WriteFont(const char* name, int kerning)
    {
        const auto path = m_temp.File(name);
        const auto bytes = BuildKerningFont(kerning);
        std::ofstream file(path, std::ios::binary);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        EXPECT_TRUE(file.good());
        return path.generic_string();
    }

    testkit::TempDir m_temp{"dynamic-font-source"}; ///< フォントの書き出し先。
    renderer::DynamicFontSource m_source; ///< 調べるフォント。
};

} // namespace

/// @brief 同じ組は何度聞いても同じ値を返し、逆順の組とは混ざらない。
TEST_F(DynamicFontSourceTest, KerningIsStableForRepeatedPairsAndKeepsTheirOrder)
{
    ASSERT_TRUE(m_temp.IsValid());
    ASSERT_TRUE(m_source.Load(WriteFont("Kerning.ttf", -100), 100.0f));
    for (int round = 0; round < 2; ++round) {
        EXPECT_NEAR(m_source.GetKerning(U'A', U'B'), -10.0f, testkit::kTolerance);
        EXPECT_NEAR(m_source.GetKerning(U'B', U'A'), 0.0f, testkit::kTolerance);
    }
}

/// @brief 大きさやフォントを変えて読み直すと、前に調べた字詰め量は残らない。
TEST_F(DynamicFontSourceTest, KerningFollowsTheSizeAndTheFontAfterReload)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto narrow = WriteFont("Narrow.ttf", -100);
    ASSERT_TRUE(m_source.Load(narrow, 100.0f));
    ASSERT_NEAR(m_source.GetKerning(U'A', U'B'), -10.0f, testkit::kTolerance);

    ASSERT_TRUE(m_source.Load(narrow, 200.0f));
    EXPECT_NEAR(m_source.GetKerning(U'A', U'B'), -20.0f, testkit::kTolerance);

    ASSERT_TRUE(m_source.Load(WriteFont("Wide.ttf", 50), 200.0f));
    EXPECT_NEAR(m_source.GetKerning(U'A', U'B'), 10.0f, testkit::kTolerance);
}

} // namespace fbzz::tests
