/// @file    DynamicFontSourceTests.cpp
/// @brief   動的フォントの字詰め量・文字画像の配置・ファイルの共有が、繰り返しの照会とフォントの読み直しで正しく保たれることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Text/DynamicFontSource.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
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

/// @brief 表を 1 つの TrueType ファイルにまとめる。
template<std::size_t Count>
std::vector<char> AssembleFont(const std::array<FontTable, Count>& tables)
{
    constexpr int HEADER_BYTES = 12;
    constexpr int RECORD_BYTES = 16;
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

/// @brief "A" の後に "B" が続くときだけ字詰めする、最小の TrueType フォントを組み立てる。1 em は 1000 フォント単位。
/// @param[in] kerning "A" と "B" の間の字詰め量 (フォント単位)。
/// @see https://learn.microsoft.com/en-us/typography/opentype/spec/kern kern table
std::vector<char> BuildKerningFont(int kerning)
{
    return AssembleFont(std::array{
        FontTable{"cmap", {0, 1, 3, 1, 0, 12, 6, 14, 0, 'A', 2, 1, 2}},
        FontTable{"glyf", {0}},
        FontTable{"head", {1, 0, 1, 0, 0, 0, 0, 0, 0, 1000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
        FontTable{"hhea", {1, 0, 800, -200, 0, 700, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3}},
        FontTable{"hmtx", {600, 0, 700, 0, 700, 0}},
        FontTable{"kern", {0, 1, 0, 20, 1, 1, 0, 0, 0, 1, 2, kerning}},
        FontTable{"loca", {0, 0, 0, 0}},
        FontTable{"maxp", {1, 0, 3}},
    });
}

constexpr int FIRST_PAIRED_CODE = 0x1f; ///< BuildEveryPairFont が持つ最初の文字。空白 (印字できる最初の文字) の 1 つ前。
constexpr int LAST_PAIRED_CODE = 0x7f; ///< BuildEveryPairFont が持つ最後の文字。"~" (印字できる最後の文字) の 1 つ後。
constexpr int PAIRED_CODE_COUNT = LAST_PAIRED_CODE - FIRST_PAIRED_CODE + 1; ///< BuildEveryPairFont が持つ文字の数。

/// @brief BuildEveryPairFont の、組ごとに違う字詰め量 (フォント単位)。
constexpr int PairKerning(int previous, int next)
{
    return (previous - FIRST_PAIRED_CODE) * PAIRED_CODE_COUNT + (next - FIRST_PAIRED_CODE) + 1;
}

/// @brief 印字できる ASCII とその両隣の、全部の組に違う字詰め量を持たせたフォントを組み立てる。1 em は 1000 フォント単位。
/// @see https://learn.microsoft.com/en-us/typography/opentype/spec/kern Kerning table, Format 0
std::vector<char> BuildEveryPairFont()
{
    constexpr int PAIR_COUNT = PAIRED_CODE_COUNT * PAIRED_CODE_COUNT;
    constexpr int SUBTABLE_BYTES = 14 + PAIR_COUNT * 6;
    FontTable cmap{"cmap", {0, 1, 3, 1, 0, 12, 6, 10 + PAIRED_CODE_COUNT * 2, 0, FIRST_PAIRED_CODE, PAIRED_CODE_COUNT}};
    FontTable hmtx{"hmtx", {600, 0}};
    FontTable kern{"kern", {0, 1, 0, SUBTABLE_BYTES, 1, PAIR_COUNT, 0, 0, 0}};
    FontTable loca{"loca", {0, 0}};
    for (int previous = FIRST_PAIRED_CODE; previous <= LAST_PAIRED_CODE; ++previous) {
        cmap.data.push_back(previous - FIRST_PAIRED_CODE + 1);
        hmtx.data.insert(hmtx.data.end(), {700, 0});
        loca.data.push_back(0);
        for (int next = FIRST_PAIRED_CODE; next <= LAST_PAIRED_CODE; ++next) {
            kern.data.insert(kern.data.end(), {previous - FIRST_PAIRED_CODE + 1, next - FIRST_PAIRED_CODE + 1, PairKerning(previous, next)});
        }
    }
    return AssembleFont(std::array{
        cmap,
        FontTable{"glyf", {0}},
        FontTable{"head", {1, 0, 1, 0, 0, 0, 0, 0, 0, 1000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
        FontTable{"hhea", {1, 0, 800, -200, 0, 700, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, PAIRED_CODE_COUNT + 1}},
        hmtx, kern, loca,
        FontTable{"maxp", {1, 0, PAIRED_CODE_COUNT + 1}},
    });
}

constexpr int SHAPE_COUNT = 30; ///< BuildShapeFont が形を持たせる文字の数。"A" から続く。

/// @brief "A" から SHAPE_COUNT 個の文字に、大きさの違う長方形を割り当てたフォントを組み立てる。
/// @see https://learn.microsoft.com/en-us/typography/opentype/spec/glyf Simple glyph description
std::vector<char> BuildShapeFont()
{
    // 文字 1 つは、点 4 つの輪郭 1 本。座標は前の点との差を 16 bit で並べる。
    constexpr int GLYPH_WORDS = 17;
    constexpr int ON_CURVE_PAIR = 0x0101; ///< 曲線の上の点 2 つぶんのフラグ。
    FontTable cmap{"cmap", {0, 1, 3, 1, 0, 12, 6, 10 + SHAPE_COUNT * 2, 0, 'A', SHAPE_COUNT}};
    FontTable glyf{"glyf", {}};
    FontTable hmtx{"hmtx", {500, 0}};
    FontTable loca{"loca", {0}};
    for (int shape = 0; shape < SHAPE_COUNT; ++shape) {
        const int width = 200 + shape * 20;
        const int height = 700 - shape * 15;
        cmap.data.push_back(shape + 1);
        loca.data.push_back(shape * GLYPH_WORDS);
        hmtx.data.insert(hmtx.data.end(), {width + 100, 50});
        glyf.data.insert(glyf.data.end(), {1, 50, 0, 50 + width, height, 3, 0, ON_CURVE_PAIR, ON_CURVE_PAIR,
            50, 0, width, 0, 0, height, 0, -height});
    }
    loca.data.push_back(SHAPE_COUNT * GLYPH_WORDS);
    return AssembleFont(std::array{
        cmap, glyf,
        FontTable{"head", {1, 0, 1, 0, 0, 0, 0, 0, 0, 1000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
        FontTable{"hhea", {1, 0, 800, -200, 0, 700, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, SHAPE_COUNT + 1}},
        hmtx, loca,
        FontTable{"maxp", {1, 0, SHAPE_COUNT + 1}},
    });
}

/// @brief 書き込まれた画素を持ち続ける、1 画素 1 バイトの動的テクスチャ。
class PixelTexture final : public renderer::ITexture {
public:
    PixelTexture(uint32_t width, uint32_t height) : pixels(static_cast<std::size_t>(width) * height), m_width(width), m_height(height) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    bool UpdateRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* source, uint32_t srcRowPitch) override
    {
        const auto* const rows = static_cast<const uint8_t*>(source);
        for (uint32_t row = 0; row < height; ++row) {
            const uint8_t* const first = rows + static_cast<std::size_t>(row) * srcRowPitch;
            std::copy(first, first + width, pixels.begin() + (static_cast<std::ptrdiff_t>(y) + row) * m_width + x);
        }
        ++updates;
        return true;
    }
    std::vector<uint8_t> pixels; ///< 現在の画素。
    int updates = 0; ///< 書き換えの回数。

private:
    uint32_t m_width; ///< 横幅 [px]。
    uint32_t m_height; ///< 縦幅 [px]。
};

/// @brief 動的テクスチャの生成だけに応える描画器。
class AtlasRenderer final : public renderer::IRenderer {
public:
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override {}
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}

private:
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t) override { return {}; }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeDynamicTexture(uint32_t width, uint32_t height, renderer::DynamicTextureFormat) override
    {
        return std::make_unique<PixelTexture>(width, height);
    }
};

/// @brief 1 つのフォントから育てた文字の表と、アトラスのページ。
struct GrownAtlas {
    std::unordered_map<char32_t, renderer::FontGlyph> glyphs; ///< 登録した文字。
    std::vector<renderer::ResourceHandle<renderer::TextureTag>> pages; ///< アトラスのテクスチャ。
};

class DynamicFontSourceTest : public testkit::Fixture {
protected:
    /// @brief 字詰め量を指定したフォントをファイルへ書く。
    /// @return 書いたファイルのパス。
    std::string WriteFont(const char* name, int kerning) { return WriteBytes(name, BuildKerningFont(kerning)); }
    /// @brief 組み立てたフォントをファイルへ書く。
    /// @return 書いたファイルのパス。
    std::string WriteBytes(const char* name, const std::vector<char>& bytes)
    {
        const auto path = m_temp.File(name);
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

/// @brief 印字できる ASCII とその両隣の、どの 2 文字の組も、初めて聞いたときも 2 度目も自分の値を返す。
TEST_F(DynamicFontSourceTest, EveryAsciiPairKeepsItsOwnKerning)
{
    ASSERT_TRUE(m_temp.IsValid());
    // 1 フォント単位を 1 px にして、値をそのまま比べる。
    ASSERT_TRUE(m_source.Load(WriteBytes("EveryPair.ttf", BuildEveryPairFont()), 1000.0f));
    for (int round = 0; round < 2; ++round) {
        for (int previous = FIRST_PAIRED_CODE; previous <= LAST_PAIRED_CODE; ++previous) {
            for (int next = FIRST_PAIRED_CODE; next <= LAST_PAIRED_CODE; ++next) {
                const float kerning = m_source.GetKerning(static_cast<char32_t>(previous), static_cast<char32_t>(next));
                ASSERT_NEAR(kerning, static_cast<float>(PairKerning(previous, next)), 0.01f)
                    << "前の文字 " << previous << " / 次の文字 " << next << " / " << round;
            }
        }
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

/// @brief 同じファイルは、使っている間だけ 1 度の読み込みを共有する。書き換えたファイルは読み直す。
TEST_F(DynamicFontSourceTest, SourcesShareAnOpenFileUntilItChanges)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto path = WriteFont("Shared.ttf", -100);
    const auto written = std::filesystem::last_write_time(path);
    ASSERT_TRUE(m_source.Load(path, 100.0f));

    // 大きさと更新時刻が同じまま中身だけを変えると、共有したかどうかが字詰め量に現れる。
    WriteFont("Shared.ttf", 50);
    std::filesystem::last_write_time(path, written);
    renderer::DynamicFontSource larger;
    ASSERT_TRUE(larger.Load(path, 200.0f));
    EXPECT_NEAR(larger.GetKerning(U'A', U'B'), -20.0f, testkit::kTolerance);

    std::filesystem::last_write_time(path, written + std::chrono::seconds(10));
    renderer::DynamicFontSource changed;
    ASSERT_TRUE(changed.Load(path, 100.0f));
    EXPECT_NEAR(changed.GetKerning(U'A', U'B'), 5.0f, testkit::kTolerance);
    EXPECT_NEAR(m_source.GetKerning(U'A', U'B'), -10.0f, testkit::kTolerance) << "先に読んだフォントは、読んだときの中身を使い続ける";

    // 使うフォントが無くなれば中身を手放し、次は読み直す。
    const auto current = std::filesystem::last_write_time(path);
    changed = renderer::DynamicFontSource();
    WriteFont("Shared.ttf", -200);
    std::filesystem::last_write_time(path, current);
    ASSERT_TRUE(changed.Load(path, 100.0f));
    EXPECT_NEAR(changed.GetKerning(U'A', U'B'), -20.0f, testkit::kTolerance);
    EXPECT_FALSE(changed.Load(m_temp.File("Missing.ttf").generic_string(), 100.0f));
}

/// @brief まとめて足した文字は、1 文字ずつ足したときと同じ位置・同じ画素になる。転送は、まとめて 1 回で済む。
TEST_F(DynamicFontSourceTest, GlyphsAddedTogetherMatchGlyphsAddedOneByOne)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto path = WriteBytes("Shapes.ttf", BuildShapeFont());
    renderer::DynamicFontSource separate;
    ASSERT_TRUE(m_source.Load(path, 48.0f) && separate.Load(path, 48.0f));
    AtlasRenderer device;
    renderer::ResourceManager resources(device);

    // 形の無い空白と、同じ文字の繰り返しも混ぜる。
    std::vector<char32_t> codes{U' ', U'A'};
    for (int shape = 0; shape < SHAPE_COUNT; ++shape) {
        codes.push_back(U'A' + static_cast<char32_t>(shape));
    }
    GrownAtlas together;
    GrownAtlas oneByOne;
    EXPECT_TRUE(m_source.AddGlyphs(codes, together.glyphs, together.pages, resources));
    EXPECT_FALSE(m_source.AddGlyphs(codes, together.glyphs, together.pages, resources));
    for (const char32_t code : codes) {
        separate.AddGlyphs({code}, oneByOne.glyphs, oneByOne.pages, resources);
    }

    ASSERT_EQ(together.glyphs.size(), static_cast<std::size_t>(SHAPE_COUNT) + 1);
    ASSERT_EQ(oneByOne.glyphs.size(), together.glyphs.size());
    for (const auto& [code, glyph] : together.glyphs) {
        SCOPED_TRACE(static_cast<unsigned>(code));
        const auto& other = oneByOne.glyphs.at(code);
        EXPECT_EQ(glyph.u0, other.u0);
        EXPECT_EQ(glyph.v0, other.v0);
        EXPECT_EQ(glyph.u1, other.u1);
        EXPECT_EQ(glyph.v1, other.v1);
        EXPECT_EQ(glyph.xOffset, other.xOffset);
        EXPECT_EQ(glyph.yOffset, other.yOffset);
        EXPECT_EQ(glyph.advance, other.advance);
        EXPECT_EQ(glyph.page, other.page);
        EXPECT_EQ(glyph.width > 0.0f, code != U' ');
    }
    ASSERT_EQ(together.pages.size(), 1u);
    ASSERT_EQ(oneByOne.pages.size(), 1u);
    const auto& atlas = static_cast<const PixelTexture&>(*resources.Get(together.pages[0]));
    const auto& expected = static_cast<const PixelTexture&>(*resources.Get(oneByOne.pages[0]));
    EXPECT_TRUE(atlas.pixels == expected.pixels);
    EXPECT_GT(std::count(atlas.pixels.begin(), atlas.pixels.end(), uint8_t{255}), 1000) << "長方形の内側が焼かれていない";
    EXPECT_EQ(atlas.updates, 1);
}

} // namespace fbzz::tests
