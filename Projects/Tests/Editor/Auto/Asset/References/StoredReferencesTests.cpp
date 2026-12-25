/// @file    StoredReferencesTests.cpp
/// @brief   保存形式ごとの参照の取り出しと、数だけの長い配列の読み飛ばしを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "Asset/References/StoredDocument.hpp"
#include "Asset/References/StoredReferences.hpp"
#include <Engine/Format/FzAssetFormat.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <TestKit/TestKit.hpp>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {

using namespace editor::assetrefs;

/// @brief 地形の高さのように、数だけが並ぶ長い配列を作る。1 行に 10 個ずつ書く。
std::string NumberRows(std::size_t rows)
{
    std::string text = "[\n";
    for (std::size_t row = 0; row < rows; ++row) {
        text += "0.25, -1.5e-3, 3, 4, 5, 6, 7, 8, 9, 10,\n";
    }
    return text + "]";
}

class StoredReferencesTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
    }

    [[nodiscard]] std::string Path(const std::string& name) const { return util::path_util::ToUtf8(m_temp.File(name)); }

    [[nodiscard]] bool Write(const std::string& name, const std::string& text)
    {
        return util::file_io::WriteText(m_temp.File(name), text);
    }

    testkit::TempDir m_temp{"stored-references"}; ///< テストごとのファイルの置き場。
};

/// @brief 高さの配列を読み飛ばしても、その後ろにある材質の位置と行番号は元のファイルと同じ。
TEST_F(StoredReferencesTest, KeepsFieldsAndLinesAfterLongNumericArrays)
{
    ASSERT_TRUE(Write("Tile.terrain", "[terrain]\nheightData = " + NumberRows(500) + "\nlayerMaterials = ['Assets/Grass.mat',\n 'Assets/Rock.mat']\n"));

    const StoredFile file = ReadStoredFile(Path("Tile.terrain"));

    ASSERT_EQ(file.state, StoredReadState::OK);
    EXPECT_FALSE(file.limited);
    ASSERT_EQ(file.strings.size(), 2u);
    EXPECT_EQ(file.strings[0].value, "Assets/Grass.mat");
    EXPECT_EQ(file.strings[0].field, "terrain.layerMaterials[0]");
    EXPECT_EQ(file.strings[0].line, 504u);
    EXPECT_EQ(file.strings[1].field, "terrain.layerMaterials[1]");
    EXPECT_EQ(file.strings[1].line, 505u);
}

/// @brief 読み飛ばした配列も、保存されていた要素数を答える。座標は 1 組を 1 つと数える。
TEST_F(StoredReferencesTest, RemembersTheElementCountOfSkippedArrays)
{
    std::string positions = "[";
    for (int index = 0; index < 400; ++index) {
        positions += "[1.0, 2.0, 3.0],";
    }
    ASSERT_TRUE(Write("Grove.meshinstances",
        "[placements]\nids = " + NumberRows(200) + "\npositions = " + positions + "]\nshort = [1, 2, 3]\nempty = []\n"));

    const StoredDocument document = ReadStoredDocument(Path("Grove.meshinstances"));

    ASSERT_EQ(document.state, StoredReadState::OK);
    const auto size = [&](const char* name) { return document.ArraySize(*document.table["placements"][name].as_array()); };
    EXPECT_EQ(size("ids"), 2000u);
    EXPECT_EQ(size("positions"), 400u);
    EXPECT_EQ(size("short"), 3u);
    EXPECT_EQ(size("empty"), 0u);
}

/// @brief 文字列・コメント・数以外を含む配列の中身は落とさない。
TEST_F(StoredReferencesTest, SkipsOnlyArraysMadeOfNumbers)
{
    const std::string numbers = NumberRows(200);
    const std::string mixed = "mixed = [" + std::string(5000, ' ') + "1, 'Assets/A.mat']\n";
    const std::string quoted = "note = '''x = " + numbers + "'''\n";
    const std::string comment = "# y = [" + std::string(5000, '1') + "]\n";
    std::string text = mixed + quoted + comment;
    const std::string original = text;

    EXPECT_TRUE(SkipNumericArrays(text).empty());

    EXPECT_EQ(text, original);
}

/// @brief 名前や説明文は落とし、パスと GUID だけを残す。長すぎる参照を飛ばしたことは結果に残る。
TEST_F(StoredReferencesTest, KeepsOnlyStringsThatCanNameAnAsset)
{
    ASSERT_TRUE(Write("Props.scene",
        "name = 'Crate'\n"
        "sibling = 'Main.scene'\n"
        "guid = '0123456789ABCDEF0123456789abcdef'\n"
        "reference = 'guid:0123456789abcdef0123456789abcdef:2|Assets/Crate.fbx'\n"));
    ASSERT_TRUE(Write("Long.scene", "path = 'Assets/" + std::string(2000, 'a') + "'\n"));

    const StoredFile file = ReadStoredFile(Path("Props.scene"));
    const StoredFile limited = ReadStoredFile(Path("Long.scene"));

    std::vector<std::string> fields;
    for (const auto& text : file.strings) {
        fields.push_back(text.field);
    }
    EXPECT_THAT(fields, ::testing::UnorderedElementsAre("sibling", "guid", "reference"));
    EXPECT_FALSE(file.limited);
    EXPECT_TRUE(limited.strings.empty());
    EXPECT_TRUE(limited.limited);
}

/// @brief 環境光の記述とビットマップフォントは、隣に置いた画像を名前だけで指す。
TEST_F(StoredReferencesTest, ResolvesImagesPlacedNextToTheirOwner)
{
    asset::FzIblHeader header{};
    std::memcpy(header.magic, "FZIBL", 5);
    constexpr std::string_view SKY_IMAGE = "Sky_env.dds";
    std::memcpy(header.envCubemapPath, SKY_IMAGE.data(), SKY_IMAGE.size());
    std::memset(header.brdfLutPath, 'b', sizeof(header.brdfLutPath)); // 終端の無い欄
    ASSERT_TRUE(util::file_io::WriteBinary(m_temp.File("Sky.ibl"), &header, sizeof(header)));
    ASSERT_TRUE(Write("Title.fnt", "info face=\"Title\"\npage id=0 file=\"Title_0.png\"\r\npage id=1 file=Title_1.png\r\nchar id=65\n"));
    ASSERT_TRUE(Write("Old.fnt", "lineHeight 32\n"));

    const StoredFile sky = ReadStoredFile(Path("Sky.ibl"));
    const StoredFile title = ReadStoredFile(Path("Title.fnt"));
    const StoredFile old = ReadStoredFile(Path("Old.fnt"));

    ASSERT_EQ(sky.strings.size(), 2u);
    EXPECT_EQ(sky.strings[0].value, Path("Sky_env.dds"));
    EXPECT_EQ(sky.strings[0].field, "envCubemapPath");
    EXPECT_EQ(sky.strings[1].value, Path(std::string(sizeof(header.brdfLutPath), 'b')));
    ASSERT_EQ(title.strings.size(), 2u);
    EXPECT_EQ(title.strings[0].value, Path("Title_0.png"));
    EXPECT_EQ(title.strings[0].line, 2u);
    EXPECT_EQ(title.strings[1].value, Path("Title_1.png"));
    ASSERT_EQ(old.strings.size(), 1u);
    EXPECT_EQ(old.strings[0].value, Path("Old.png"));
}

/// @brief スクリプトからは、引用符の中のパス・GUID と、引用符の無い Assets/ の並びを拾う。
TEST_F(StoredReferencesTest, CollectsPathsFromScriptText)
{
    const auto strings = CollectTextStrings(
        "Load(\"Assets/Radio/\" + clip + \".wav\");\n"
        "char quote = '\"'; Play(\"Assets\\\\Hit.wav\");\n"
        "var m = new MaterialAssetRef(\"0123456789abcdef0123456789abcdef\");\n"
        "Log(\"ready\"); // don't move Assets/Icon.png, it's shared\n");

    std::vector<std::pair<std::string, std::uint32_t>> found;
    for (const auto& text : strings) {
        found.emplace_back(text.value, text.line);
    }
    EXPECT_THAT(found, ::testing::ElementsAre(
        ::testing::Pair("Assets/Radio/", 1u), ::testing::Pair("Assets\\Hit.wav", 2u),
        ::testing::Pair("0123456789abcdef0123456789abcdef", 3u), ::testing::Pair("Assets/Icon.png", 4u)));
}

/// @brief 大きすぎるファイルは読まず、壊れたファイルと無いファイルは別の理由で返す。
TEST_F(StoredReferencesTest, ReportsWhyAFileWasNotRead)
{
    ASSERT_TRUE(Write("Big.mat", std::string(100, ' ')));
    ASSERT_TRUE(Write("Bad.mat", "value = ["));

    EXPECT_EQ(ReadStoredFile(Path("Big.mat"), 99).state, StoredReadState::OVERSIZED);
    EXPECT_EQ(ReadStoredFile(Path("Big.mat"), 100).state, StoredReadState::OK);
    EXPECT_EQ(ReadStoredFile(Path("Bad.mat")).state, StoredReadState::MALFORMED);
    EXPECT_EQ(ReadStoredFile(Path("Missing.mat")).state, StoredReadState::UNREADABLE);
}

} // namespace
} // namespace fbzz::tests
