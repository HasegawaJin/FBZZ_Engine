/// @file    ProjectDocumentMigrationTests.cpp
/// @brief   プロジェクト一括移行 (MigrateProjectDocuments) が、旧形式の文書だけを現行形式で書き直し、旧拡張子を改名することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Asset/Material/FiberMaterialSettings.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Terrain/FzTerrainFormat.hpp>
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Scene/Serialization/ProjectDocumentMigration.hpp>
#include <toml++/toml.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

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

/// @brief FZTN v1 (2 × 1 頂点・6 層・密な重み) のバイト列を作る。頂点 0 は 6 層すべてに重みを持ち、頂点 1 は層 5 だけ。
std::vector<std::uint8_t> OldFztnBytes()
{
    constexpr std::uint32_t layerCount = 6;
    asset::FzTerrainHeader header{};
    std::memcpy(header.magic, "FZTN", 4);
    header.version = 1;
    header.columns = 2;
    header.rows = 1;
    header.layerCount = layerCount;
    const std::uint8_t dense[layerCount * 2] = { 10, 20, 60, 40, 50, 75, 0, 0, 0, 0, 0, 255 };
    const float heights[2] = { 0.25f, 0.5f };
    const std::vector<char> paths(layerCount * asset::FZTERRAIN_PATH_LEN, '\0');
    std::vector<std::uint8_t> bytes;
    const auto append = [&](const void* data, std::size_t size) {
        const auto* begin = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), begin, begin + size);
    };
    append(&header, sizeof(header));
    append(paths.data(), paths.size());
    append(heights, sizeof(heights));
    append(dense, sizeof(dense));
    return bytes;
}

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

/// @brief バイナリの .terrain (FZTN v1) も、TOML の .terrain と並べて数えられ、現行版で書き直される。
TEST_F(ProjectDocumentMigrationTest, ApplyRewritesOldBinaryTerrainToTheSameRuntimeValues)
{
    ASSERT_TRUE(m_temp.IsValid());
    const std::vector<std::uint8_t> legacy = OldFztnBytes();
    const std::filesystem::path binaryPath = m_temp.File("Assets/Terrain/Binary.terrain");
    std::filesystem::create_directories(binaryPath.parent_path());
    ASSERT_TRUE(util::file_io::WriteBinary(binaryPath, legacy.data(), legacy.size()));
    const auto tomlPath = Write("Terrain/Text.terrain", kOldTerrain);

    const scene::ProjectMigrationReport inspect = scene::MigrateProjectDocuments(m_temp.Path(), false);
    EXPECT_EQ(inspect.needed, 2u);
    EXPECT_EQ(inspect.failed, 0u);
    EXPECT_NE(Find(inspect, "Assets/Terrain/Binary.terrain"), nullptr);
    std::vector<std::uint8_t> untouched;
    ASSERT_TRUE(util::file_io::ReadBinary(binaryPath, untouched));
    EXPECT_EQ(untouched, legacy) << "dry-run は書き換えない";

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), true);
    EXPECT_EQ(report.rewritten, 2u);
    EXPECT_EQ(report.failed, 0u);

    asset::TerrainAsset loaded;
    ASSERT_TRUE(asset::FzTerrainSerializer{}.Load(binaryPath.string(), loaded));
    ASSERT_EQ(loaded.splatIndices.size(), 8u);
    // 頂点 0 は重みの大きい順 (層 5, 2, 4, 3)。旧読み込みが畳んだ結果と同じ。
    EXPECT_EQ(std::vector<std::uint8_t>(loaded.splatIndices.begin(), loaded.splatIndices.begin() + 4),
              (std::vector<std::uint8_t>{ 5, 2, 4, 3 }));
    EXPECT_EQ(loaded.splatIndices[4], 5);
    EXPECT_EQ(loaded.splatWeights[4], 255);
    EXPECT_EQ(loaded.heightData, (std::vector<float>{ 0.25f, 0.5f }));
    EXPECT_FLOAT_EQ(loaded.heightBlendDepth, 0.2f);
    EXPECT_EQ(loaded.layerMaterialPaths.size(), 6u);

    toml::parse_result terrainDoc = toml::parse(Read(tomlPath));
    ASSERT_TRUE(terrainDoc.succeeded());
    EXPECT_TRUE(terrainDoc.table()["terrain"].as_table()->contains("splatIndices"));

    EXPECT_EQ(scene::MigrateProjectDocuments(m_temp.Path(), true).needed, 0u);
}

/// @brief 壊れた FZTN v1 は書き換えず、失敗として報告する。
TEST_F(ProjectDocumentMigrationTest, ApplyReportsTruncatedBinaryTerrainWithoutWriting)
{
    ASSERT_TRUE(m_temp.IsValid());
    std::vector<std::uint8_t> legacy = OldFztnBytes();
    legacy.resize(legacy.size() - 3);
    const std::filesystem::path path = m_temp.File("Assets/Terrain/Broken.terrain");
    std::filesystem::create_directories(path.parent_path());
    ASSERT_TRUE(util::file_io::WriteBinary(path, legacy.data(), legacy.size()));

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), true);

    EXPECT_EQ(report.failed, 1u);
    EXPECT_EQ(report.rewritten, 0u);
    std::vector<std::uint8_t> after;
    ASSERT_TRUE(util::file_io::ReadBinary(path, after));
    EXPECT_EQ(after, legacy);
}

/// @brief .mat の grassShading は planarShading へ改名され、旧読み込みと同じ照明モデルの値になる。
TEST_F(ProjectDocumentMigrationTest, ApplyRenamesMaterialShadingKeyToTheSameRuntimeValue)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto oldPath = Write("Materials/Old.mat", "version=1\n[params]\ngrassShading=0.75\nroughness=0.4\n");
    const auto bothPath = Write("Materials/Both.mat", "version=1\n[params]\ngrassShading=0.9\nplanarShading=0.2\n");
    const std::string current = "version=1\n[params]\nplanarShading=1.0\n";
    const auto currentPath = Write("Materials/Current.mat", current);

    const scene::ProjectMigrationReport inspect = scene::MigrateProjectDocuments(m_temp.Path(), false);
    EXPECT_EQ(inspect.needed, 2u);
    EXPECT_EQ(Find(inspect, "Assets/Materials/Current.mat"), nullptr);

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), true);
    EXPECT_EQ(report.rewritten, 2u);
    EXPECT_EQ(report.failed, 0u);
    EXPECT_EQ(Read(currentPath), current) << "現行形式の文書には触れない";

    asset::MaterialAssetAuthoring migrated;
    ASSERT_TRUE(asset::LoadMaterialAssetFromFile(util::path_util::ToUtf8(oldPath), migrated));
    EXPECT_FALSE(migrated.params.contains("grassShading"));
    EXPECT_FLOAT_EQ(asset::ResolveFiberMaterial(migrated).m_planarShading, 0.75f);
    EXPECT_FLOAT_EQ(migrated.params.at("roughness")[0], 0.4f) << "ほかのキーは保つ";
    asset::MaterialAssetAuthoring both;
    ASSERT_TRUE(asset::LoadMaterialAssetFromFile(util::path_util::ToUtf8(bothPath), both));
    EXPECT_FLOAT_EQ(asset::ResolveFiberMaterial(both).m_planarShading, 0.2f) << "新キーが優先";

    EXPECT_EQ(scene::MigrateProjectDocuments(m_temp.Path(), true).needed, 0u);
}

/// @brief 親を名前でしか指さない .scene は、名前が一意なら親の ID を得る。決められない子は失敗として報告し、書き換えない。
TEST_F(ProjectDocumentMigrationTest, ApplyAssignsParentIdsToNameOnlyParentsAndReportsAmbiguousOnes)
{
    ASSERT_TRUE(m_temp.IsValid());
    const auto okPath = Write("Scenes/Names.scene",
        "[[gameobjects]]\nname='Root'\ninstanceId='root'\n"
        "[[gameobjects]]\nname='Child'\ninstanceId='child'\nparent='Root'\n");
    const std::string ambiguous =
        "[[gameobjects]]\nname='Same'\ninstanceId='a'\n"
        "[[gameobjects]]\nname='Same'\ninstanceId='b'\n"
        "[[gameobjects]]\nname='Child'\ninstanceId='c'\nparent='Same'\n";
    const auto ambiguousPath = Write("Scenes/Ambiguous.scene", ambiguous);

    const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(m_temp.Path(), true);

    EXPECT_EQ(report.needed, 2u);
    EXPECT_EQ(report.rewritten, 1u);
    EXPECT_EQ(report.failed, 1u);
    const auto* failure = Find(report, "Assets/Scenes/Ambiguous.scene");
    ASSERT_NE(failure, nullptr);
    EXPECT_FALSE(failure->error.empty());
    EXPECT_EQ(Read(ambiguousPath), ambiguous);

    toml::parse_result document = toml::parse(Read(okPath));
    ASSERT_TRUE(document.succeeded());
    EXPECT_EQ(document.table()["gameobjects"][1]["parentInstanceId"].value_or(std::string{}), "root");
    EXPECT_EQ(document.table()["gameobjects"][1]["parent"].value_or(std::string{}), "Root") << "名前は表示用に残る";
}

} // namespace fbzz::tests
