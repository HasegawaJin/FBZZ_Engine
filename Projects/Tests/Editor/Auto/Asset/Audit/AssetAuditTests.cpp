/// @file    AssetAuditTests.cpp
/// @brief   小さなプロジェクトを作り、使っていない素材・重複・テクスチャの量・LOD の無いモデルの判定を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "Asset/Audit/AssetAudit.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Model/Format/FzModelFormat.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <TestKit/TestKit.hpp>
#include "../../../../Engine/Fixtures/SmallTextures.hpp"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {

using namespace editor::assetaudit;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

class AssetAuditTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
    }

    void TearDown() override
    {
        asset::AssetDatabase::Shutdown();
        EngineFixture::TearDown();
    }

    /// @brief プロジェクトルートからのパスを絶対パスにし、入れるフォルダーも用意する。
    [[nodiscard]] std::filesystem::path Place(const std::string& relative) const
    {
        const auto path = m_temp.Path() / util::path_util::FromUtf8(relative);
        static_cast<void>(util::dir_util::EnsureParentDirectory(path));
        return path;
    }

    void Write(const std::string& relative, const std::string& text) const
    {
        ASSERT_TRUE(util::file_io::WriteText(Place(relative), text)) << relative;
    }

    /// @brief 素材と、決まった GUID を持つ .meta を書く。
    void WriteWithGuid(const std::string& relative, const std::string& guid, const std::string& text) const
    {
        Write(relative, text);
        Write(relative + ".meta", "[meta]\nguid = '" + guid + "'\n");
    }

    [[nodiscard]] AuditReport Run(const std::stop_token& stop = {}) const
    {
        asset::AssetDatabase::Init(util::path_util::ToUtf8(m_temp.Path() / "Assets"));
        AuditProgress progress;
        return RunAssetAudit(util::path_util::ToUtf8(m_temp.Path()), progress, stop);
    }

    /// @brief 使っていない素材を、パスと参照元の組で返す。
    [[nodiscard]] static std::vector<std::pair<std::string, std::string>> Unused(const AuditReport& report)
    {
        std::vector<std::pair<std::string, std::string>> result;
        for (const auto& entry : report.unused) {
            result.emplace_back(entry.path, entry.referrer);
        }
        return result;
    }

    testkit::TempDir m_temp{"asset-audit"}; ///< プロジェクトのルートにする一時フォルダー。
};

/// @brief 三角形を triangles 個だけ持つ .obj の本文。
std::string ObjWithTriangles(int triangles)
{
    std::string text = "o Shape\n";
    for (int index = 0; index < triangles; ++index) {
        text += "f 1/1/1 2/2/1 3/3/1\n";
    }
    return text;
}

/// @brief LOD ごとのサブメッシュの三角形数を指定して、頂点を持たない .fzasset を書く。
void WriteBakedModel(const std::filesystem::path& path, const std::vector<std::vector<std::uint32_t>>& lods)
{
    std::vector<std::uint8_t> bytes;
    const auto append = [&bytes](const auto& value) {
        const std::size_t offset = bytes.size();
        bytes.resize(offset + sizeof(value));
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    };
    asset::FzModelHeader header{};
    std::memcpy(header.magic, "FZMD", sizeof(header.magic));
    header.version = asset::FZMODEL_VERSION;
    header.lodCount = static_cast<std::uint32_t>(lods.size());
    append(header);
    for (const auto& submeshes : lods) {
        append(asset::FzLodHeader{0.0f, static_cast<std::uint32_t>(submeshes.size())});
        for (const std::uint32_t triangles : submeshes) {
            asset::FzSubmeshHeader submesh{};
            submesh.indexCount = triangles * 3;
            append(submesh);
            append(asset::FzSubmeshExtensionV3{});
            bytes.resize(bytes.size() + submesh.indexCount * sizeof(std::uint32_t));
        }
    }
    ASSERT_TRUE(util::file_io::WriteBinary(path, bytes.data(), bytes.size()));
}

/// @brief シーンからたどれる素材は使用中とし、使われていないマテリアルだけが指す画像には参照元を添える。
TEST_F(AssetAuditTest, FollowsReferencesFromScenesToTheirTextures)
{
    Write("Assets/Main.scene", "prefab = 'Assets/Boat.prefab'\n");
    Write("Assets/Boat.prefab", "material = 'Assets/Hull.mat'\n");
    Write("Assets/Hull.mat", "albedo = 'Assets/Hull.png'\n");
    Write("Assets/Hull.png", "hull");
    Write("Assets/Old.mat", "albedo = 'Assets/Old.png'\n");
    Write("Assets/Old.png", "a large old image");
    Write("Assets/Lost.wav", "x");

    const AuditReport report = Run();

    EXPECT_FALSE(report.cancelled);
    EXPECT_THAT(Unused(report), ElementsAre(
        Pair("Assets/Old.mat", ""), Pair("Assets/Old.png", "Assets/Old.mat"), Pair("Assets/Lost.wav", "")))
        << "大きい順に並ぶ";
}

/// @brief パスの書き方が違っても、GUID・サイドカー名・Assets を省いたパス・移動前のパスのどれでも使用中になる。
TEST_F(AssetAuditTest, AcceptsEveryWayToNameAnAsset)
{
    WriteWithGuid("Assets/ByGuid.png", "11111111111111111111111111111111", "a");
    WriteWithGuid("Assets/ByBareGuid.png", "22222222222222222222222222222222", "b");
    Write("Assets/ByMeta.png", "c");
    Write("Assets/Icons/Relative.png", "d");
    Write("Assets/ByHint.png", "e");
    Write("Assets/Rock.obj", "o Rock\n");
    Write("Assets/Main.scene",
        "a = 'guid:11111111111111111111111111111111|Assets/Before/Moved.png'\n"
        "b = '22222222222222222222222222222222'\n"
        "c = 'Assets\\ByMeta.png.meta::sprite::frame'\n"
        "d = 'Icons/Relative.png'\n"
        "e = 'guid:33333333333333333333333333333333|Assets/ByHint.png'\n"
        "f = 'Assets/Rock.obj:0'\n");

    EXPECT_THAT(Unused(Run()), IsEmpty());
}

/// @brief スクリプトが継ぎ足すパス、拡張子を省いたフォント、データファイルの一覧も使用中とみなす。
TEST_F(AssetAuditTest, TreatsPartialPathsInCodeAndSettingsAsUse)
{
    Write("Assets/Radio/Hello.wav", "a");
    Write("Assets/Icons/Sword.png", "b");
    Write("Assets/Fonts/Title-Variable_wdth,wght.ttf", "c");
    Write("Assets/Levels/Cave.prefab", "name = 'Cave'\n");
    Write("Assets/Radio2.wav", "d");
    Write("Assets/Player.cs", "Play(\"Assets/Radio/\" + clip + \".wav\"); Show($\"Icons/{item}.png\");");
    Write("Assets/levels.json", "{\"levels\": [\"Assets/Levels/Cave.prefab\"]}");
    Write("ProjectSettings/ProjectSettings.toml", "default_font = 'Assets/Fonts/Title-Variable_wdth,wght'\n");

    const AuditReport report = Run();

    EXPECT_THAT(Unused(report), IsEmpty()) << "Radio2.wav は途中まで同じ名前なので、余分に使用中とみなす";
}

/// @brief マテリアルを割り当てていないエフェクトが使う素材は、どこにも書かれていなくても使用中とみなす。
TEST_F(AssetAuditTest, KeepsMaterialsTheEngineLoadsByName)
{
    Write("Assets/Materials/Particles/ParticleFallback.mat", "albedo = 'Assets/Glow.png'\n");
    Write("Assets/Materials/Particles/Smoke_Alpha.mat", "name = 'Smoke'\n");
    Write("Assets/Glow.png", "a");

    EXPECT_THAT(Unused(Run()), ElementsAre(Pair("Assets/Materials/Particles/Smoke_Alpha.mat", "")));
}

/// @brief 配布しないファイル・シーン・コード・編集用のブラシは挙げず、ブラシだけが指すモデルは参照元付きで挙げる。
TEST_F(AssetAuditTest, SkipsFilesThatAreNotPackagedOrOnlyUsedWhileEditing)
{
    Write("Assets/_source/Boat.png", "a");
    Write("Assets/Boat.png.bak", "b");
    Write("Assets/Unused.scene", "name = 'scene'\n");
    Write("Assets/Helper.hlsl", "float4 Main();");
    Write("Assets/Birch.terrainpaint", "[[mesh.parts]]\nmesh = 'Assets/Birch.obj:0'\n");
    Write("Assets/Birch.obj", "o Birch\n");

    EXPECT_THAT(Unused(Run()), ElementsAre(Pair("Assets/Birch.obj", "Assets/Birch.terrainpaint")));
}

/// @brief 取り込みで作られたマテリアルの画像は、原本のモデルが使われていれば使用中になる。
TEST_F(AssetAuditTest, AttributesGeneratedMaterialsToTheirSourceModel)
{
    const std::string guid = "1234567890abcdef1234567890abcdef";
    WriteWithGuid("Assets/Robot.fbx", guid, "model");
    Write("Assets/Robot_albedo.png", "a");
    Write("Library/Baked/" + guid + "/materials/Body.mat", "albedo = 'Assets/Robot_albedo.png'\n");
    Write("Assets/Main.scene", "model = 'Assets/Robot.fbx:0'\n");

    EXPECT_THAT(Unused(Run()), IsEmpty());

    Write("Assets/Main.scene", "model = ''\n");
    EXPECT_THAT(Unused(Run()), UnorderedElementsAre(
        Pair("Assets/Robot.fbx", ""), Pair("Assets/Robot_albedo.png", "Assets/Robot.fbx")));

    // シーンが、生成されたマテリアルだけを直接指しても、原本は使われている。
    Write("Assets/Main.scene", "material = 'guid:" + asset::AssetDatabase::DeriveGuid(guid, "materials/Body.mat") + "'\n");
    EXPECT_THAT(Unused(Run()), IsEmpty());
}

/// @brief 同じ中身のファイルだけを組にし、使っている側が分かる。大きさが同じでも中身が違えば組にしない。
TEST_F(AssetAuditTest, GroupsFilesWithIdenticalContent)
{
    Write("Assets/Main.scene", "a = 'Assets/A/Grass.png'\n");
    Write("Assets/A/Grass.png", "0123456789");
    Write("Assets/B/Grass copy.png", "0123456789");
    Write("Assets/B/Dirt.png", "9876543210");
    Write("Assets/Small1.wav", "xy");
    Write("Assets/Small2.wav", "xy");
    Write("Assets/Small3.wav", "xy");
    Write("Assets/_work/Grass.png", "0123456789");
    Write("Assets/Shaders/compiled/A.cso", "0123456789");
    Write("Assets/Shaders/compiled/B.cso", "0123456789");

    const AuditReport report = Run();

    ASSERT_EQ(report.duplicates.size(), 2u);
    EXPECT_EQ(report.duplicates[0].bytes, 10u);
    EXPECT_EQ(report.duplicates[0].WastedBytes(), 10u);
    ASSERT_EQ(report.duplicates[0].files.size(), 2u) << "配布しない作業用の控えと、作り直せる生成物は数えない";
    EXPECT_EQ(report.duplicates[0].files[0].path, "Assets/A/Grass.png");
    EXPECT_TRUE(report.duplicates[0].files[0].used);
    EXPECT_EQ(report.duplicates[0].files[1].path, "Assets/B/Grass copy.png");
    EXPECT_FALSE(report.duplicates[0].files[1].used);
    EXPECT_EQ(report.duplicates[1].files.size(), 3u);
    EXPECT_EQ(report.duplicates[1].WastedBytes(), 4u);
}

/// @brief テクスチャは GPU で使う量の順に並び、圧縮できる画像には圧縮した場合の量が付く。
TEST_F(AssetAuditTest, OrdersTexturesByGpuMemory)
{
    ASSERT_TRUE(WriteStripedPng(Place("Assets/Stripes.png")));
    ASSERT_TRUE(WriteTga(Place("Assets/Big.tga"), 16, 16, 200));
    Write("Assets/Broken.png", "not an image");
    Write("Assets/Sky.hdr", "source of the environment light");
    Write("Assets/Main.scene", "a = 'Assets/Stripes.png'\n");

    const AuditReport report = Run();

    ASSERT_EQ(report.textures.size(), 2u);
    EXPECT_EQ(report.textures[0].path, "Assets/Big.tga");
    EXPECT_EQ(report.textures[0].gpuBytes, 16u * 16u * 4u);
    EXPECT_EQ(report.textures[0].compressedBytes, 0u) << "ミップを作れない形式は圧縮できない";
    EXPECT_FALSE(report.textures[0].used);
    EXPECT_EQ(report.textures[1].path, "Assets/Stripes.png");
    EXPECT_EQ(report.textures[1].width, 8u);
    EXPECT_EQ(report.textures[1].height, 4u);
    EXPECT_EQ(report.textures[1].format, "RGBA8");
    EXPECT_EQ(report.textures[1].gpuBytes, (32u + 8u + 2u + 1u) * 4u);
    EXPECT_EQ(report.textures[1].compressedBytes, 32u + 16u + 16u + 16u);
    EXPECT_TRUE(report.textures[1].used);
    EXPECT_THAT(report.coverage.unknownTextures, ElementsAre("Assets/Broken.png"));
}

/// @brief 2 段以上の LODGroup に入った描画個体を除き、残りをモデルごとにまとめて数える。
TEST_F(AssetAuditTest, FindsRenderersOutsideLodGroups)
{
    Write("Assets/Tower.obj", ObjWithTriangles(20) + "f 1 2 3 4 5\n");
    Write("Assets/Crate.obj", ObjWithTriangles(7));
    Write("Assets/Far.obj", ObjWithTriangles(3));
    Write("Assets/Main.scene",
        "[[gameobjects]]\ninstanceId = 'group'\n"
        "[[gameobjects.LODGroupComponent.levels]]\nrenderers = ['near']\n"
        "[[gameobjects.LODGroupComponent.levels]]\nrenderers = ['far']\n"
        "[[gameobjects]]\ninstanceId = 'near'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Tower.obj:0'\n"
        "[[gameobjects]]\ninstanceId = 'far'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Far.obj:0'\n"
        "[[gameobjects]]\ninstanceId = 'alone'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Tower.obj:0'\n"
        "[[gameobjects]]\ninstanceId = 'single'\n"
        "[[gameobjects.LODGroupComponent.levels]]\nrenderers = ['crate']\n"
        "[[gameobjects]]\ninstanceId = 'crate'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Crate.obj:0'\n"
        "[[gameobjects]]\ninstanceId = 'shape'\n[gameobjects.MeshRenderer]\nmesh = 'primitive:sphere'\n");
    Write("Assets/Unplaced.prefab",
        "[[gameobjects]]\ninstanceId = 'root'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Far.obj:0'\n");

    const AuditReport report = Run();

    ASSERT_EQ(report.models.size(), 2u) << "LODGroup に入ったものと、使われていないプレハブのものは出ない";
    EXPECT_EQ(report.models[0].path, "Assets/Tower.obj");
    EXPECT_EQ(report.models[0].triangles, 23u) << "五角形は三角形 3 つ";
    EXPECT_EQ(report.models[0].placements, 1u);
    EXPECT_THAT(report.models[0].owners, ElementsAre("Assets/Main.scene"));
    EXPECT_EQ(report.models[1].path, "Assets/Crate.obj") << "1 段だけの LODGroup は軽いモデルへ切り替わらない";
}

/// @brief シーンはプレハブの中身を書き写して持つので、置いた数はシーンの側だけを数える。シーンに無いプレハブは、中の数を使う。
TEST_F(AssetAuditTest, CountsPrefabContentsOnlyWhenNoScenePlacesThem)
{
    const std::string renderer = "[[gameobjects]]\ninstanceId = 'a'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Lamp.obj:0'\n";
    Write("Assets/Lamp.obj", ObjWithTriangles(4));
    Write("Assets/Lamp.prefab", renderer);
    Write("Assets/Main.scene", "prefab = 'Assets/Lamp.prefab'\n" + renderer);

    const AuditReport placed = Run();
    ASSERT_EQ(placed.models.size(), 1u);
    EXPECT_EQ(placed.models[0].placements, 1u);
    EXPECT_THAT(placed.models[0].owners, ElementsAre("Assets/Lamp.prefab", "Assets/Main.scene"));

    Write("Assets/Main.scene", "prefab = 'Assets/Lamp.prefab'\n");
    const AuditReport spawned = Run();
    ASSERT_EQ(spawned.models.size(), 1u);
    EXPECT_EQ(spawned.models[0].placements, 1u);
    EXPECT_THAT(spawned.models[0].owners, ElementsAre("Assets/Lamp.prefab"));
}

/// @brief 配置データは、LOD が 1 段だけなら置いた数を掛けて挙げ、2 段以上なら挙げない。
TEST_F(AssetAuditTest, MultipliesTrianglesByInstanceCount)
{
    Write("Assets/Fern.obj", ObjWithTriangles(10));
    Write("Assets/Pine_LOD0.obj", ObjWithTriangles(100));
    Write("Assets/Pine_LOD1.obj", ObjWithTriangles(50));
    std::string ids = "[";
    for (int index = 0; index < 3000; ++index) {
        ids += std::to_string(index) + ", ";
    }
    Write("Assets/Ferns.meshinstances", "[mesh]\n[[mesh.parts]]\nmesh = 'Assets/Fern.obj:0'\nlod = 0\n[placements]\nids = " + ids + "]\n");
    Write("Assets/Pines.meshinstances",
        "[mesh]\n[[mesh.parts]]\nmesh = 'Assets/Pine_LOD0.obj:0'\nlod = 0\n"
        "[[mesh.parts]]\nmesh = 'Assets/Pine_LOD1.obj:0'\nlod = 1\n[placements]\nids = [1, 2]\n");
    Write("Assets/Rocks.fzdata", "type = 'InstanceSetAsset'\nmeshPaths = ['Assets/Pine_LOD1.obj:0']\npartLods = [0]\nids = [1, 2, 3]\n");
    Write("Assets/Main.scene", "a = 'Assets/Ferns.meshinstances'\nb = 'Assets/Pines.meshinstances'\nc = 'Assets/Rocks.fzdata'\n");

    const AuditReport report = Run();

    ASSERT_EQ(report.models.size(), 2u);
    EXPECT_EQ(report.models[0].path, "Assets/Fern.obj");
    EXPECT_EQ(report.models[0].placements, 3000u);
    EXPECT_EQ(report.models[0].placedTriangles, 30000u);
    EXPECT_EQ(report.models[1].path, "Assets/Pine_LOD1.obj");
    EXPECT_EQ(report.models[1].placedTriangles, 150u);
    EXPECT_THAT(report.models[1].owners, ElementsAre("Assets/Rocks.fzdata"));
}

/// @brief 取り込んだモデルは、置かれたメッシュの番号ごとに数える。LOD を持つモデルは挙げず、取り込んでいないモデルは数えられないと伝える。
TEST_F(AssetAuditTest, CountsImportedModelsPerMesh)
{
    const std::string kit = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const std::string tree = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    WriteWithGuid("Assets/Kit.fbx", kit, "kit");
    WriteWithGuid("Assets/Tree.fbx", tree, "tree");
    WriteWithGuid("Assets/Raw.fbx", "cccccccccccccccccccccccccccccccc", "raw");
    WriteBakedModel(Place("Library/Baked/" + kit + "/Kit.fzasset"), {{500, 20, 3}});
    WriteBakedModel(Place("Library/Baked/" + tree + "/Tree.fzasset"), {{900}, {100}});
    Write("Assets/Main.scene",
        "[[gameobjects]]\ninstanceId = '1'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Kit.fbx:1'\n"
        "[[gameobjects]]\ninstanceId = '2'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Kit.fbx:1'\n"
        "[[gameobjects]]\ninstanceId = '3'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Kit.fbx:2'\n"
        "[[gameobjects]]\ninstanceId = '4'\n[gameobjects.MeshRenderer]\nmesh = 'Assets/Tree.fbx:0'\n"
        "[[gameobjects]]\ninstanceId = '5'\n[gameobjects.SkinnedMeshRenderer]\nmodelPath = 'Assets/Raw.fbx'\n");

    const AuditReport report = Run();

    ASSERT_EQ(report.models.size(), 1u);
    EXPECT_EQ(report.models[0].path, "Assets/Kit.fbx");
    EXPECT_EQ(report.models[0].triangles, 23u) << "置かれていない 500 三角形のメッシュは数えない";
    EXPECT_EQ(report.models[0].placements, 2u);
    EXPECT_EQ(report.models[0].placedTriangles, 43u);
    EXPECT_THAT(report.coverage.unmeasuredModels, ElementsAre("Assets/Raw.fbx"));

    Write("Assets/Main.scene", "[[gameobjects]]\ninstanceId = '1'\n[gameobjects.SkinnedMeshRenderer]\nmodelPath = 'Assets/Kit.fbx'\n");
    const AuditReport whole = Run();
    ASSERT_EQ(whole.models.size(), 1u);
    EXPECT_EQ(whole.models[0].triangles, 523u) << "スキンメッシュはモデル全体を描く";
}

/// @brief 読めなかったシーンは、その先を見落としているかもしれないので名前を残す。
TEST_F(AssetAuditTest, ReportsFilesItCouldNotRead)
{
    Write("Assets/Main.scene", "value = [");
    Write("Assets/Boat.png", "a");

    const AuditReport report = Run();

    EXPECT_EQ(report.coverage.files, 2u);
    EXPECT_THAT(report.coverage.unreadable, ElementsAre("Assets/Main.scene"));
}

/// @brief 停止を頼むと、途中の結果であることを示して戻る。
TEST_F(AssetAuditTest, MarksTheReportWhenStopped)
{
    Write("Assets/Boat.png", "a");
    std::stop_source stop;
    stop.request_stop();

    EXPECT_TRUE(Run(stop.get_token()).cancelled);
}

} // namespace
} // namespace fbzz::tests
