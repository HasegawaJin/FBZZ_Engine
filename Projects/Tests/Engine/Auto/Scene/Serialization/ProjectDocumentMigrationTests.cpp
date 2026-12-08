/// @file    ProjectDocumentMigrationTests.cpp
/// @brief   プロジェクト一括移行 (MigrateProjectDocuments) が、旧形式の文書だけを現行形式で書き直し、旧拡張子を改名することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Core/Util/FileIO.hpp>
#include <Engine/Scene/Serialization/ProjectDocumentMigration.hpp>
#include <toml++/toml.hpp>

#include <algorithm>
#include <filesystem>
#include <string>

namespace fbzz::tests {
namespace {

class ProjectDocumentMigrationTest : public testkit::EngineFixture {
protected:
    /// @brief Assets 配下へ文書を書く。
    std::filesystem::path Write(const std::string& relative, const std::string& text) const
    {
        const std::filesystem::path path = m_temp.File("Assets/" + relative);
        std::filesystem::create_directories(path.parent_path());
        EXPECT_TRUE(util::file_io::WriteText(path, text));
        return path;
    }

    std::string Read(const std::filesystem::path& path) const
    {
        std::string text;
        EXPECT_TRUE(util::file_io::ReadText(path, text));
        return text;
    }

    static const scene::DocumentMigrationEntry* Find(const scene::ProjectMigrationReport& report,
                                                     const std::string& relative)
    {
        const auto it = std::find_if(report.entries.begin(), report.entries.end(),
                                     [&](const auto& entry) { return entry.path == relative; });
        return it == report.entries.end() ? nullptr : &*it;
    }

    testkit::TempDir m_temp{"projectmigration"}; ///< プロジェクトルートに使う一時ディレクトリ。
};

const char* kOldScene = "[[gameobjects]]\nname = 'Lamp'\ninstanceId = 'lamp'\n"
                        "[gameobjects.LightComponent]\ntype = 'Spot'\n";
const char* kCurrentScene = "[[gameobjects]]\nname = 'Lamp'\ninstanceId = 'lamp'\n"
                            "[gameobjects.LightComponent]\ntype = 2\n";
const char* kOldTerrain = "[terrain_asset]\nformat_version = 1\n[terrain]\ncolumns = 1\nrows = 1\n"
                          "heightData = [0.0]\nsplatData = [255, 0, 0, 0]\n";

} // namespace

/// @brief dry-run は旧形式の文書を数えるだけで、何も書き換えない。
TEST_F(ProjectDocumentMigrationTest, InspectCountsOldDocumentsWithoutWriting)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto scenePath = Write("Scenes/Old.scene", kOldScene);
    Write("Scenes/Current.scene", kCurrentScene);
    Write("Terrain/Old.terrain", kOldTerrain);
    Write("Models/Ship.fbx.meta", "guid = 'ship'\n[cache]\nsource_hash = 'abc'\n");
    Write("Models/Clean.fbx.meta", "guid = 'clean'\n");

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), false);

    EXPECT_EQ(report.needed, 3u);
    EXPECT_EQ(report.rewritten, 0u);
    EXPECT_EQ(report.failed, 0u);
    EXPECT_NE(Find(report, "Assets/Scenes/Old.scene"), nullptr);
    EXPECT_NE(Find(report, "Assets/Terrain/Old.terrain"), nullptr);
    EXPECT_NE(Find(report, "Assets/Models/Ship.fbx.meta"), nullptr);
    EXPECT_EQ(Find(report, "Assets/Scenes/Current.scene"), nullptr) << "現行形式の文書は結果に出さない";
    EXPECT_EQ(Read(scenePath), kOldScene);
}

/// @brief apply は旧形式の文書だけを現行形式で書き直し、再実行では何も起きない。
TEST_F(ProjectDocumentMigrationTest, ApplyRewritesOldDocumentsAndIsIdempotent)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto scenePath = Write("Scenes/Old.scene", kOldScene);
    const auto currentPath = Write("Scenes/Current.scene", kCurrentScene);
    const auto terrainPath = Write("Terrain/Old.terrain", kOldTerrain);
    const auto metaPath = Write("Models/Ship.fbx.meta", "guid = 'ship'\n[cache]\nsource_hash = 'abc'\n");

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), true);

    EXPECT_EQ(report.needed, 3u);
    EXPECT_EQ(report.rewritten, 3u);
    EXPECT_EQ(report.failed, 0u);
    EXPECT_EQ(Read(currentPath), kCurrentScene) << "現行形式の文書には触れない";

    toml::parse_result sceneDoc = toml::parse(Read(scenePath));
    ASSERT_TRUE(sceneDoc.succeeded());
    EXPECT_EQ(sceneDoc.table()["gameobjects"][0]["LightComponent"]["type"].value_or(int64_t{ -1 }), 2);

    toml::parse_result terrainDoc = toml::parse(Read(terrainPath));
    ASSERT_TRUE(terrainDoc.succeeded());
    ASSERT_NE(terrainDoc.table()["terrain"].as_table(), nullptr);
    EXPECT_FALSE(terrainDoc.table()["terrain"].as_table()->contains("splatData"));
    EXPECT_TRUE(terrainDoc.table()["terrain"].as_table()->contains("splatIndices"));

    toml::parse_result metaDoc = toml::parse(Read(metaPath));
    ASSERT_TRUE(metaDoc.succeeded());
    EXPECT_FALSE(metaDoc.table().contains("cache"));
    EXPECT_EQ(metaDoc.table()["guid"].value_or(std::string{}), "ship") << "guid は保つ";

    const scene::ProjectMigrationReport again = scene::MigrateProjectDocuments(m_temp.Path(), true);
    EXPECT_EQ(again.needed, 0u);
}

/// @brief 旧拡張子 (.animctrl) のコントローラーは .meta (GUID) ごと .animcontroller へ改名される。
TEST_F(ProjectDocumentMigrationTest, ApplyRenamesOldControllerWithItsMeta)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto oldPath = Write("Animation/Hero.animctrl", "name = 'Hero'\n");
    const auto oldMeta = Write("Animation/Hero.animctrl.meta", "guid = 'hero-guid'\n");

    const scene::ProjectMigrationReport inspect = scene::MigrateProjectDocuments(m_temp.Path(), false);
    EXPECT_EQ(inspect.needed, 1u);
    EXPECT_TRUE(std::filesystem::exists(oldPath)) << "dry-run は改名しない";

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), true);

    EXPECT_EQ(report.rewritten, 1u);
    EXPECT_FALSE(std::filesystem::exists(oldPath));
    EXPECT_FALSE(std::filesystem::exists(oldMeta));
    EXPECT_EQ(Read(m_temp.File("Assets/Animation/Hero.animcontroller")), "name = 'Hero'\n");
    EXPECT_EQ(Read(m_temp.File("Assets/Animation/Hero.animcontroller.meta")), "guid = 'hero-guid'\n");
}

/// @brief 改名先が既にあるときは上書きせず、失敗として報告する。
TEST_F(ProjectDocumentMigrationTest, ApplyDoesNotOverwriteAnExistingController)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto oldPath = Write("Animation/Hero.animctrl", "name = 'old'\n");
    Write("Animation/Hero.animcontroller", "name = 'current'\n");

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), true);

    EXPECT_EQ(report.failed, 1u);
    EXPECT_EQ(report.rewritten, 0u);
    EXPECT_TRUE(std::filesystem::exists(oldPath));
    EXPECT_EQ(Read(m_temp.File("Assets/Animation/Hero.animcontroller")), "name = 'current'\n");
}

} // namespace fbzz::tests
