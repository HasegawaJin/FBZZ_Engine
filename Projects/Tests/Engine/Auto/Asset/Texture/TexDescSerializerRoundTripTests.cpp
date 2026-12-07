/// @file    TexDescSerializerRoundTripTests.cpp
/// @brief   TexDescSerializer の Reflect による読み書きが、値・キー名・ファイル上の構造を保つことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <toml++/toml.hpp>
#include <string>

namespace fbzz::tests {
namespace {

using TexDescSerializerRoundTripTest = testkit::EngineFixture;

constexpr const char* GUID = "0123456789abcdef0123456789abcdef";

/// @brief 既定値以外を全キーへ入れた Sprite 設定を作る。
asset::TextureAsset MakeDistinctSprite()
{
    asset::TextureAsset texture;
    asset::TextureImportSettings& s = texture.settings;
    s.type = asset::TextureType::Sprite;
    s.compression = asset::TextureCompression::BC7;
    s.compressionQuality = asset::CompQuality::High;
    s.srgb = false;
    s.mipmaps = false;
    s.mipFilter = asset::MipFilter::Lanczos;
    s.mipSharpen = 0.25f;
    s.mipBias = -0.5f;
    s.normalizeMipmaps = true;
    s.flipGreen = true;
    s.maxSize = 1024;
    s.wrapU = asset::TextureWrap::Clamp;
    s.wrapV = asset::TextureWrap::Mirror;
    s.filter = asset::TextureFilter::Point;
    s.anisoLevel = 8;
    s.alphaMode = asset::AlphaMode::Premultiplied;
    s.alphaDither = true;
    s.spriteMode = asset::SpriteMode::Multiple;
    s.pixelsPerUnit = 32.0f;
    asset::SpriteRect a;
    a.id = "sprite-a";
    a.name = "A";
    a.x = 1;
    a.y = 2;
    a.width = 16;
    a.height = 24;
    a.pivotX = 0.25f;
    a.pivotY = 0.75f;
    a.borderLeft = 1.0f;
    a.borderTop = 2.0f;
    a.borderRight = 3.0f;
    a.borderBottom = 4.0f;
    asset::SpriteRect b;
    b.id = "sprite-b";
    b.name = "B";
    b.width = 8;
    b.height = 8;
    s.sprites = { a, b };
    return texture;
}

} // namespace

/// @brief 読み → 書き → 読みで全キーの値が同じになり、書いた本文も一致する。
TEST_F(TexDescSerializerRoundTripTest, WriteReadWriteKeepsEveryValue)
{
    testkit::TempDir dir("texdesc");
    ASSERT_TRUE(dir.IsValid());
    const std::string first = util::FileSystem::PathToUtf8(dir.File("First.png.meta"));
    const std::string second = util::FileSystem::PathToUtf8(dir.File("Second.png.meta"));
    const asset::TextureAsset source = MakeDistinctSprite();
    const asset::TexDescSerializer serializer;

    ASSERT_TRUE(serializer.Save(source, first));
    asset::TextureAsset restored;
    ASSERT_TRUE(serializer.Load(first, restored));
    EXPECT_EQ(restored.settings.type, source.settings.type);
    EXPECT_EQ(restored.settings.compression, source.settings.compression);
    EXPECT_EQ(restored.settings.compressionQuality, source.settings.compressionQuality);
    EXPECT_EQ(restored.settings.srgb, source.settings.srgb);
    EXPECT_EQ(restored.settings.mipmaps, source.settings.mipmaps);
    EXPECT_EQ(restored.settings.mipFilter, source.settings.mipFilter);
    EXPECT_FLOAT_EQ(restored.settings.mipSharpen, 0.25f);
    EXPECT_FLOAT_EQ(restored.settings.mipBias, -0.5f);
    EXPECT_EQ(restored.settings.normalizeMipmaps, source.settings.normalizeMipmaps);
    EXPECT_EQ(restored.settings.flipGreen, source.settings.flipGreen);
    EXPECT_EQ(restored.settings.maxSize, 1024u);
    EXPECT_EQ(restored.settings.wrapU, source.settings.wrapU);
    EXPECT_EQ(restored.settings.wrapV, source.settings.wrapV);
    EXPECT_EQ(restored.settings.filter, source.settings.filter);
    EXPECT_EQ(restored.settings.anisoLevel, 8u);
    EXPECT_EQ(restored.settings.alphaMode, source.settings.alphaMode);
    EXPECT_EQ(restored.settings.alphaDither, source.settings.alphaDither);
    EXPECT_EQ(restored.settings.spriteMode, asset::SpriteMode::Multiple);
    EXPECT_FLOAT_EQ(restored.settings.pixelsPerUnit, 32.0f);
    EXPECT_EQ(restored.settings.sprites, source.settings.sprites);

    ASSERT_TRUE(serializer.Save(restored, second));
    std::string firstText;
    std::string secondText;
    ASSERT_TRUE(util::FileSystem::ReadText(first, firstText));
    ASSERT_TRUE(util::FileSystem::ReadText(second, secondText));
    EXPECT_EQ(secondText, firstText);
}

/// @brief ファイル上のキー名・入れ子・型が従来のまま。
TEST_F(TexDescSerializerRoundTripTest, FileKeepsLegacyKeysAndTypes)
{
    testkit::TempDir dir("texdesc");
    ASSERT_TRUE(dir.IsValid());
    const std::string path = util::FileSystem::PathToUtf8(dir.File("Keys.png.meta"));
    ASSERT_TRUE(asset::TexDescSerializer{}.Save(MakeDistinctSprite(), path));
    std::string text;
    ASSERT_TRUE(util::FileSystem::ReadText(path, text));
    const auto parsed = toml::parse(text);
    ASSERT_TRUE(parsed);
    const toml::table* tex = parsed.table()["texture"].as_table();
    ASSERT_NE(tex, nullptr);
    EXPECT_EQ((*tex)["type"].value<std::string>(), std::string("sprite"));
    EXPECT_EQ((*tex)["compression"].value<std::string>(), std::string("BC7"));
    EXPECT_EQ((*tex)["compression_quality"].value<int64_t>(), 2);
    EXPECT_EQ((*tex)["mip_filter"].value<std::string>(), std::string("Lanczos"));
    EXPECT_EQ((*tex)["max_size"].value<int64_t>(), 1024);
    EXPECT_EQ((*tex)["aniso"].value<int64_t>(), 8);
    EXPECT_EQ((*tex)["alpha_mode"].value<std::string>(), std::string("Premultiplied"));
    EXPECT_EQ((*tex)["sprite_mode"].value<std::string>(), std::string("Multiple"));
    EXPECT_DOUBLE_EQ((*tex)["pixels_per_unit"].value_or(0.0), 32.0);
    const toml::array* sprites = (*tex)["sprites"].as_array();
    ASSERT_NE(sprites, nullptr);
    ASSERT_EQ(sprites->size(), 2u);
    const toml::table* first = sprites->at(0).as_table();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ((*first)["id"].value<std::string>(), std::string("sprite-a"));
    EXPECT_EQ((*first)["width"].value<int64_t>(), 16);
    EXPECT_DOUBLE_EQ((*first)["pivot_x"].value_or(0.0), 0.25);
    EXPECT_DOUBLE_EQ((*first)["border_bottom"].value_or(0.0), 4.0);
}

/// @brief Sprite 型でなく矩形も無ければ Sprite 用のキーを書かず、[meta] の guid は残る。
TEST_F(TexDescSerializerRoundTripTest, NonSpriteOmitsSpriteKeysAndKeepsGuid)
{
    testkit::TempDir dir("texdesc");
    ASSERT_TRUE(dir.IsValid());
    const std::string path = util::FileSystem::PathToUtf8(dir.File("Plain.png.meta"));
    ASSERT_TRUE(util::FileSystem::WriteTextAtomic(path, std::string("[meta]\nguid = '") + GUID + "'\n"));
    asset::TextureAsset texture;
    texture.settings.type = asset::TextureType::Normal;
    ASSERT_TRUE(asset::TexDescSerializer{}.Save(texture, path));
    std::string text;
    ASSERT_TRUE(util::FileSystem::ReadText(path, text));
    const auto parsed = toml::parse(text);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed.table()["meta"]["guid"].value<std::string>(), std::string(GUID));
    const toml::table* tex = parsed.table()["texture"].as_table();
    ASSERT_NE(tex, nullptr);
    EXPECT_FALSE(tex->contains("sprites"));
    EXPECT_FALSE(tex->contains("sprite_mode"));
    EXPECT_FALSE(tex->contains("pixels_per_unit"));
}

/// @brief 読み込み後の整理 (範囲の丸め・名前の無い矩形の除去・ID 補完・型ごとの既定値) が従来どおり。
TEST_F(TexDescSerializerRoundTripTest, LoadSanitizesSpritesAndAppliesTypeDefaults)
{
    testkit::TempDir dir("texdesc");
    ASSERT_TRUE(dir.IsValid());
    const std::string path = util::FileSystem::PathToUtf8(dir.File("Legacy.png.meta"));
    const std::string text = std::string("[meta]\nguid = '") + GUID + "'\n"
        "[texture]\ntype = 'normal'\npixels_per_unit = -5.0\n"
        "[[texture.sprites]]\nname = 'Keep'\npivot_x = 3.0\nborder_left = -1.0\nx = -4\n"
        "[[texture.sprites]]\npivot_x = 0.5\n";
    ASSERT_TRUE(util::FileSystem::WriteTextAtomic(path, text));
    asset::TextureAsset loaded;
    ASSERT_TRUE(asset::TexDescSerializer{}.Load(path, loaded));
    const asset::TextureImportSettings expectedDefaults = asset::DefaultSettingsForType(asset::TextureType::Normal);
    EXPECT_EQ(loaded.settings.type, asset::TextureType::Normal);
    EXPECT_EQ(loaded.settings.srgb, expectedDefaults.srgb);
    EXPECT_EQ(loaded.settings.compression, expectedDefaults.compression);
    EXPECT_FLOAT_EQ(loaded.settings.pixelsPerUnit, 0.001f);
    ASSERT_EQ(loaded.settings.sprites.size(), 1u);
    const asset::SpriteRect& sprite = loaded.settings.sprites.front();
    EXPECT_EQ(sprite.name, "Keep");
    EXPECT_FALSE(sprite.id.empty());
    EXPECT_FLOAT_EQ(sprite.pivotX, 1.0f);
    EXPECT_FLOAT_EQ(sprite.borderLeft, 0.0f);
    EXPECT_EQ(sprite.x, 0u);
}

} // namespace fbzz::tests
