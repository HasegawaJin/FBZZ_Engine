/// @file    AssetReferenceScanTests.cpp
/// @brief   実際の保存参照・不明な来歴・範囲外入力と明示更新の境界を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-24
#include "Asset/References/AssetReferenceScan.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/TestKit.hpp>
#include <filesystem>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::tests {

class AssetReferenceScanTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        // ワーカーを畳んだ後の Submit は、呼んだスレッドでその場で走る。読み込みの進み方を Advance の回数だけで決める。
        TaskSystem::Init(1);
        TaskSystem::Shutdown();
        ASSERT_TRUE(m_temp.IsValid());
        std::error_code error;
        std::filesystem::create_directories(m_temp.Path() / "Assets", error);
        ASSERT_FALSE(error);
    }

    void TearDown() override
    {
        asset::AssetDatabase::Shutdown();
        EngineFixture::TearDown();
    }

    std::string Root() const { return util::path_util::ToUtf8(m_temp.Path()); }
    std::string Path(const std::string& relative) const
    {
        return util::path_util::ToUtf8(m_temp.Path() / util::path_util::FromUtf8(relative));
    }
    bool Write(const std::string& relative, const std::string& text)
    {
        const auto path = util::path_util::FromUtf8(Path(relative));
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        return !error && util::file_io::WriteText(path, text);
    }
    editor::AssetSearchEntry Entry(const std::string& relative) const
    {
        return {Path(relative), relative, util::path_util::GetFilename(relative),
            util::path_util::GetExtension(relative)};
    }
    editor::assetrefs::Request Request(const std::string& target, std::vector<editor::AssetSearchEntry> entries) const
    {
        return {Root(), Path(target), 17, asset::AssetDatabase::Revision(), std::move(entries)};
    }
    void Finish(editor::assetrefs::Scan& scan)
    {
        for (size_t step = 0; step < 32 && !scan.Result().finished; ++step) scan.Advance(1);
        ASSERT_TRUE(scan.Result().finished);
    }

    testkit::TempDir m_temp{"asset-reference-scan"};
};

/// @brief Cycles retain their evidence, do not revisit nodes and never turn a GUID hint into a resolved edge.
TEST_F(AssetReferenceScanTest, GraphKeepsCyclesAndUnresolvedAuthority)
{
    const std::string prefabGuid = "11111111111111111111111111111111";
    const std::string materialGuid = "22222222222222222222222222222222";
    const std::string missingGuid = "33333333333333333333333333333333";
    ASSERT_TRUE(Write("Assets/Root.prefab", "material = 'Assets/Other.mat'\n"));
    ASSERT_TRUE(Write("Assets/Root.prefab.meta", "[meta]\nguid = '" + prefabGuid + "'\n"));
    ASSERT_TRUE(Write("Assets/Other.mat",
        "root = 'guid:" + prefabGuid + "'\n"
        "missing = 'guid:" + missingGuid + ":4|Assets/Root.prefab'\n"
        "legacy_missing = 'Assets/Missing.mat'\n"
        "note = 'Assets/Missing.mat in the old demo'\n"
        "bad_suffix = 'guid:" + materialGuid + "extra'\n"));
    ASSERT_TRUE(Write("Assets/Other.mat.meta", "[meta]\nguid = '" + materialGuid + "'\n"));
    asset::AssetDatabase::Init(Path("Assets"));

    editor::assetrefs::GraphScan graph;
    graph.Begin({Root(), prefabGuid, 17, asset::AssetDatabase::Revision(),
        {Entry("Assets/Other.mat"), Entry("Assets/Root.prefab")}}, 4);
    graph.Advance(1);
    EXPECT_FALSE(graph.Result().finished);
    graph.Advance(1);
    const auto& report = graph.Result();
    ASSERT_TRUE(report.finished);
    EXPECT_FALSE(report.limited);
    ASSERT_EQ(report.outgoing.hops.size(), 4u);
    EXPECT_EQ(report.outgoing.relatedCount, 3u);
    EXPECT_EQ(report.outgoing.brokenCount, 2u);
    EXPECT_FALSE(report.outgoing.depthLimited);
    const auto& first = report.edges[report.outgoing.hops[0].edge];
    EXPECT_EQ(first.kind, "path");
    EXPECT_EQ(report.nodes[first.target].guid, materialGuid);
    for (const auto& hop : report.outgoing.hops) {
        const auto& edge = report.edges[hop.edge];
        if (edge.field == "legacy_missing") {
            EXPECT_EQ(report.nodes[edge.target].state, editor::assetrefs::GraphNodeState::MISSING_PATH);
            EXPECT_EQ(report.nodes[edge.target].path, "Assets/Missing.mat");
        }
        if (edge.field != "missing") {
            continue;
        }
        EXPECT_EQ(hop.distance, 2u);
        EXPECT_EQ(edge.suffix, ":4");
        EXPECT_EQ(edge.hint, "Assets/Root.prefab");
        EXPECT_EQ(report.nodes[edge.target].guid, missingGuid);
        EXPECT_TRUE(report.nodes[edge.target].path.empty());
        EXPECT_EQ(report.nodes[edge.target].state, editor::assetrefs::GraphNodeState::MISSING_GUID);
    }
}

/// @brief Finds codec GUID and nested path values with owner and field evidence.
TEST_F(AssetReferenceScanTest, FindsCodecGuidAndNestedPathValuesWithOwnerAndFieldEvidence)
{
    ASSERT_TRUE(Write("Assets/Textures/船 Boat.png", "source"));
    asset::AssetDatabase::Init(Path("Assets"));
    toml::table material;
    material.insert("textures", toml::table{{"albedo", Path("Assets/Textures/船 Boat.png")}});
    asset::EncodeGuidRefs(material);
    std::ostringstream saved;
    saved << material;
    ASSERT_NE(saved.str().find("guid:"), std::string::npos);
    ASSERT_TRUE(Write("Assets/Materials/Hull.mat", saved.str()));
    ASSERT_TRUE(Write("Assets/Scenes/Harbor.scene",
        "[[entities]]\n[entities.renderer]\ntextures = ['Assets/Textures/船 Boat.png']\n"));
    editor::assetrefs::Scan scan;

    scan.Begin(Request("Assets/Textures/船 Boat.png", {Entry("Assets/Scenes/Harbor.scene"), Entry("Assets/Materials/Hull.mat")}));
    Finish(scan);

    const auto& report = scan.Result();
    ASSERT_EQ(report.owners.size(), 2u);
    EXPECT_EQ(report.owners[0].kind, "Material");
    ASSERT_EQ(report.owners[0].evidence.size(), 1u);
    EXPECT_EQ(report.owners[0].evidence[0].kind, "GUID value");
    EXPECT_EQ(report.owners[0].evidence[0].field, "textures.albedo");
    EXPECT_GT(report.owners[0].evidence[0].line, 0u);
    EXPECT_EQ(report.owners[1].kind, "Scene");
    EXPECT_EQ(report.owners[1].evidence[0].field, "entities[0].renderer.textures[0]");
}

/// @brief Finds dependencies in dedicated paint and placement formats.
/// @see Docs/design/terrain-scatter.md 専用形式は mesh.parts に GUID 参照を保存する。
TEST_F(AssetReferenceScanTest, FindsDependenciesInDedicatedPaintAndPlacementFormats)
{
    ASSERT_TRUE(Write("Assets/Pine.fbx", "mesh"));
    const std::string guid = "1234567890abcdef1234567890abcdef";
    ASSERT_TRUE(Write("Assets/Pine.fbx.meta", "[meta]\nguid = '" + guid + "'\n"));
    asset::AssetDatabase::Init(Path("Assets"));
    ASSERT_EQ(asset::AssetDatabase::TryGetGuidFromPath(Path("Assets/Pine.fbx")), guid);
    const auto reference = "guid:" + guid;
    ASSERT_TRUE(Write("Assets/Pine.terrainpaint", "[[mesh.parts]]\nmesh='" + reference + "'\n"));
    ASSERT_TRUE(Write("Assets/Pine.meshinstances", "[[mesh.parts]]\nmesh='" + reference + "'\n"));
    editor::assetrefs::Scan scan;
    scan.Begin(Request("Assets/Pine.fbx", {Entry("Assets/Pine.terrainpaint"), Entry("Assets/Pine.meshinstances")}));
    Finish(scan);
    ASSERT_EQ(scan.Result().owners.size(), 2u);
    EXPECT_EQ(scan.Result().unsupported, 0u);
    std::vector<std::pair<std::string, std::string>> owners;
    for (const auto& owner : scan.Result().owners) {
        owners.emplace_back(owner.path, owner.kind);
        ASSERT_EQ(owner.evidence.size(), 1u);
        EXPECT_EQ(owner.evidence[0].kind, "GUID value");
        EXPECT_EQ(owner.evidence[0].field, "mesh.parts[0].mesh");
    }
    EXPECT_THAT(owners, ::testing::UnorderedElementsAre(
        ::testing::Pair(Path("Assets/Pine.terrainpaint"), "Terrain paint"),
        ::testing::Pair(Path("Assets/Pine.meshinstances"), "Mesh instances")));
}

/// @brief Ignores comments substrings script loads and unknown GUID suffixes.
TEST_F(AssetReferenceScanTest, IgnoresCommentsSubstringsScriptLoadsAndUnknownGuidSuffixes)
{
    ASSERT_TRUE(Write("Assets/Boat.png", "source"));
    ASSERT_TRUE(Write("Assets/Boat.png.meta", "[meta]\nguid = '11111111111111111111111111111111'\n"));
    ASSERT_TRUE(Write("Assets/Test.scene",
        "# texture = 'Assets/Boat.png'\n"
        "note = 'Use Assets/Boat.png during testing'\n"
        "near = 'Assets/Boat.png.backup'\n"
        "bad = 'guid:11111111111111111111111111111111extra'\n"));
    ASSERT_TRUE(Write("Assets/Load.cs", "var value = Load(\"Assets/Boat.png\");"));
    editor::assetrefs::Scan scan;

    scan.Begin(Request("Assets/Boat.png", {Entry("Assets/Test.scene"), Entry("Assets/Load.cs")}));
    Finish(scan);

    EXPECT_TRUE(scan.Result().owners.empty());
    EXPECT_EQ(scan.Result().unsupported, 1u);
    EXPECT_EQ(scan.Result().parsed, 1u);
}

/// @brief Keeps GUID authority separate from an unresolved hint.
TEST_F(AssetReferenceScanTest, KeepsGuidAuthoritySeparateFromAnUnresolvedHint)
{
    ASSERT_TRUE(Write("Assets/Boat.png", "source"));
    ASSERT_TRUE(Write("Assets/Other.png", "source"));
    asset::AssetDatabase::Init(Path("Assets"));
    const std::string otherGuid = asset::AssetDatabase::TryGetGuidFromPath(Path("Assets/Other.png"));
    ASSERT_FALSE(otherGuid.empty());
    ASSERT_TRUE(Write("Assets/Stale.mat", "texture = 'guid:" + otherGuid + "|Assets/Boat.png'\n"));
    ASSERT_TRUE(Write("Assets/Unresolved.mat",
        "texture = 'guid:eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee|Assets/Boat.png'\n"));
    editor::assetrefs::Scan scan;

    scan.Begin(Request("Assets/Boat.png", {Entry("Assets/Stale.mat"), Entry("Assets/Unresolved.mat")}));
    Finish(scan);

    ASSERT_EQ(scan.Result().owners.size(), 1u);
    EXPECT_EQ(scan.Result().owners[0].path, Path("Assets/Unresolved.mat"));
    EXPECT_EQ(scan.Result().owners[0].evidence[0].kind, "Unresolved GUID hint (unverified)");
    EXPECT_EQ(scan.Result().unresolvedHints, 1u);
}

/// @brief Resolves texture sidecar aliases and keeps selected sprite suffix exact.
TEST_F(AssetReferenceScanTest, ResolvesTextureSidecarAliasesAndKeepsSelectedSpriteSuffixExact)
{
    ASSERT_TRUE(Write("Assets/Atlas.png", "source"));
    ASSERT_TRUE(Write("Assets/A.scene",
        "image = 'Assets\\Atlas.png.meta'\n"
        "first = 'Assets/Atlas.png.meta::sprite::sprite-one'\n"
        "second = 'Assets/Atlas.png::sprite::sprite-two'\n"));
    const auto request = Request("Assets/Atlas.png", {Entry("Assets/A.scene")});
    editor::assetrefs::Scan scan;

    scan.Begin(request);
    Finish(scan);
    ASSERT_EQ(scan.Result().owners.size(), 1u);
    EXPECT_EQ(scan.Result().owners[0].evidence.size(), 3u);
    auto selectedSprite = request;
    selectedSprite.targetPath += "::sprite::sprite-one";
    scan.Begin(std::move(selectedSprite));
    Finish(scan);

    ASSERT_EQ(scan.Result().owners.size(), 1u);
    ASSERT_EQ(scan.Result().owners[0].evidence.size(), 1u);
    EXPECT_EQ(scan.Result().owners[0].evidence[0].field, "first");
    EXPECT_FALSE(util::file_io::Exists(Path("Assets/Atlas.png.meta")));
}

/// @brief Reports only recorded import metadata without filename classification.
TEST_F(AssetReferenceScanTest, ReportsOnlyRecordedImportMetadataWithoutFilenameClassification)
{
    ASSERT_TRUE(Write("Assets/Imported_Verification_Blender.fbx", "source"));
    editor::assetrefs::Scan scan;

    scan.Begin(Request("Assets/Imported_Verification_Blender.fbx", {}));

    EXPECT_TRUE(scan.Result().metadata.sourceDcc.empty());
    EXPECT_TRUE(scan.Result().metadata.importer.empty());
    EXPECT_EQ(scan.Result().metadata.importerVersion, -1);
    ASSERT_TRUE(Write("Assets/Imported_Verification_Blender.fbx.meta",
        "[model]\nsource_dcc = 'Auto'\nimporter = 'ModelImporter'\nimporter_version = 4\n"));
    scan.Begin(Request("Assets/Imported_Verification_Blender.fbx", {}));

    EXPECT_EQ(scan.Result().metadata.sourceDcc, "Auto");
    EXPECT_EQ(scan.Result().metadata.importer, "ModelImporter");
    EXPECT_EQ(scan.Result().metadata.importerVersion, 4);
}

/// @brief Refresh replaces the owned snapshot and completed scans do not read again.
TEST_F(AssetReferenceScanTest, RefreshReplacesTheOwnedSnapshotAndCompletedScansDoNotReadAgain)
{
    ASSERT_TRUE(Write("Assets/Boat.png", "source"));
    ASSERT_TRUE(Write("Assets/A.scene", "texture = 'Assets/Boat.png'\n"));
    ASSERT_TRUE(Write("Assets/B.mat", "name = 'empty'\n"));
    const auto request = Request("Assets/Boat.png", {Entry("Assets/A.scene"), Entry("Assets/B.mat")});
    editor::assetrefs::Scan scan;
    scan.Begin(request);

    scan.Advance(1);
    EXPECT_EQ(scan.Result().processed, 1u);
    EXPECT_FALSE(scan.Result().finished);
    Finish(scan);
    ASSERT_EQ(scan.Result().owners.size(), 1u);
    const auto firstBytes = scan.Result().bytesRead;
    ASSERT_TRUE(Write("Assets/A.scene", "name = 'changed'\n"));
    scan.Advance();

    EXPECT_EQ(scan.Result().bytesRead, firstBytes);
    EXPECT_EQ(scan.Result().owners.size(), 1u);
    EXPECT_TRUE(scan.MatchesSnapshot(Root(), 17, request.databaseRevision));
    EXPECT_FALSE(scan.MatchesSnapshot(Root(), 18, request.databaseRevision));
    EXPECT_FALSE(scan.MatchesSnapshot(Root(), 17, request.databaseRevision + 1));
    EXPECT_FALSE(scan.MatchesSnapshot(Path("OtherProject"), 17, request.databaseRevision));
    scan.Begin(request);
    Finish(scan);

    EXPECT_EQ(scan.Result().generation, 2u);
    EXPECT_TRUE(scan.Result().owners.empty());
}

/// @brief Reports missing malformed and oversized files without creating metadata.
TEST_F(AssetReferenceScanTest, ReportsMissingMalformedAndOversizedFilesWithoutCreatingMetadata)
{
    ASSERT_TRUE(Write("Assets/Boat.png", "source"));
    ASSERT_TRUE(Write("Assets/Bad.scene", "value = ["));
    ASSERT_TRUE(Write("Assets/Huge.scene", std::string(33, 'x')));
    auto request = Request("Assets/Boat.png",
        {Entry("Assets/Bad.scene"), Entry("Assets/Huge.scene"), Entry("Assets/Missing.scene")});
    request.maxFileBytes = 32;
    editor::assetrefs::Scan scan;

    scan.Begin(std::move(request));
    Finish(scan);

    EXPECT_EQ(scan.Result().malformed, 1u);
    EXPECT_EQ(scan.Result().oversized, 1u);
    EXPECT_TRUE(scan.Result().limited);
    EXPECT_EQ(scan.Result().unreadable, 1u);
    EXPECT_TRUE(scan.Result().owners.empty());
    EXPECT_FALSE(util::file_io::Exists(Path("Assets/Boat.png.meta")));
}

/// @brief Finds references behind long height arrays, in image-based lighting and, only when asked, in scripts.
TEST_F(AssetReferenceScanTest, FindsReferencesInLargeTerrainsDescriptorsAndRequestedScripts)
{
    ASSERT_TRUE(Write("Assets/Rock.dds", "source"));
    std::string heights = "[";
    while (heights.size() < 3 * 1024 * 1024) {
        heights += "0.125, 0.25, 0.5, 1.0,\n";
    }
    ASSERT_TRUE(Write("Assets/Hill.terrain", "[terrain]\nheightData = " + heights + "]\ntexture = 'Assets/Rock.dds'\n"));
    std::string descriptor("FZIBL");
    descriptor.resize(16, '\0');
    descriptor += "Rock.dds";
    descriptor.resize(16 + 4 * 256, '\0');
    ASSERT_TRUE(Write("Assets/Sky.ibl", descriptor));
    ASSERT_TRUE(Write("Assets/Load.cs", "var value = Load(\"Assets/Rock.dds\");"));
    auto request = Request("Assets/Rock.dds", {Entry("Assets/Hill.terrain"), Entry("Assets/Sky.ibl"), Entry("Assets/Load.cs")});
    editor::assetrefs::Scan scan;
    scan.Begin(request);
    Finish(scan);

    ASSERT_EQ(scan.Result().owners.size(), 2u);
    EXPECT_FALSE(scan.Result().limited);
    EXPECT_EQ(scan.Result().owners[0].kind, "Terrain");
    EXPECT_EQ(scan.Result().owners[0].evidence[0].field, "terrain.texture");
    EXPECT_EQ(scan.Result().owners[1].kind, "Image-based lighting");
    EXPECT_EQ(scan.Result().owners[1].evidence[0].field, "envCubemapPath");

    request.includeText = true;
    scan.Begin(request);
    scan.Finish();
    ASSERT_EQ(scan.Result().owners.size(), 3u);
    EXPECT_EQ(scan.Result().owners[1].kind, "Script");
    EXPECT_EQ(scan.Result().owners[1].evidence[0].line, 1u);
}

/// @brief Uses existing derived GUID mapping for a direct generated target.
TEST_F(AssetReferenceScanTest, UsesExistingDerivedGuidMappingForADirectGeneratedTarget)
{
    constexpr const char* SOURCE_GUID = "1234567890abcdef1234567890abcdef";
    const std::string generated = std::string("Library/Baked/") + SOURCE_GUID + "/materials/Hull.mat";
    ASSERT_TRUE(Write(generated, "name = 'Hull'\n"));
    asset::AssetDatabase::Init(Path("Assets"));
    const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(Path(generated));
    ASSERT_EQ(guid, asset::AssetDatabase::DeriveGuid(SOURCE_GUID, "materials/Hull.mat"));
    ASSERT_FALSE(guid.empty());
    ASSERT_TRUE(Write("Assets/Harbor.scene", "material = 'guid:" + guid + "|" + generated + "'\n"));
    editor::assetrefs::Scan scan;

    scan.Begin(Request(generated, {Entry("Assets/Harbor.scene")}));
    Finish(scan);

    ASSERT_EQ(scan.Result().owners.size(), 1u);
    EXPECT_EQ(scan.Result().owners[0].evidence[0].kind, "GUID value");
    EXPECT_FALSE(util::file_io::Exists(Path(generated + ".meta")));
}

} /// @note namespace fbzz::tests
