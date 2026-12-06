/// @file    AssetPathTests.cpp
/// @brief   Editor 内で共有する "Assets/..." 起点パスの正規化。
/// @author  Hasegawa Jin
/// @date    2026-09-10
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Core/Util/FileSystem.hpp>

#include <filesystem>
#include <string>

namespace fbzz::tests {

using editor::NormalizeAssetPath;
using editor::ToProjectAssetDiskPath;

class AssetPathTest : public testkit::EngineFixture {};

/// @brief Keeps a path that is already relative to assets.
TEST_F(AssetPathTest, KeepsAPathThatIsAlreadyRelativeToAssets)
{
    EXPECT_EQ(NormalizeAssetPath("Assets/Models/Player.fbx"), "Assets/Models/Player.fbx");
}

/// @brief Converts backslashes to forward slashes.
TEST_F(AssetPathTest, ConvertsBackslashesToForwardSlashes)
{
    EXPECT_EQ(NormalizeAssetPath("Assets\\Models\\Player.fbx"), "Assets/Models/Player.fbx");
}

/// @brief Capitalises a lower case assets prefix.
TEST_F(AssetPathTest, CapitalisesALowerCaseAssetsPrefix)
{
    // 索引のキーは大小を吸収するが、保存される文字列は 1 通りに揃えたい。
    EXPECT_EQ(NormalizeAssetPath("assets/Models/Player.fbx"), "Assets/Models/Player.fbx");
}

/// @brief Trims an absolute path down to the assets root.
TEST_F(AssetPathTest, TrimsAnAbsolutePathDownToTheAssetsRoot)
{
    EXPECT_EQ(NormalizeAssetPath("C:/proj/GreenWare/Assets/Models/Player.fbx"),
              "Assets/Models/Player.fbx");
    EXPECT_EQ(NormalizeAssetPath("C:\\proj\\GreenWare\\Assets\\Models\\Player.fbx"),
              "Assets/Models/Player.fbx");
}

/// @brief Trims an absolute path with a lower case assets segment.
TEST_F(AssetPathTest, TrimsAnAbsolutePathWithALowerCaseAssetsSegment)
{
    EXPECT_EQ(NormalizeAssetPath("C:/proj/greenware/assets/Models/Player.fbx"),
              "Assets/Models/Player.fbx");
}

/// @brief Leaves a path with no assets segment alone.
TEST_F(AssetPathTest, LeavesAPathWithNoAssetsSegmentAlone)
{
    // Assets の外 (エンジン内蔵の素材など) は勝手に切り詰めない。
    EXPECT_EQ(NormalizeAssetPath("C:/proj/Library/Baked/abc/Player.fzasset"),
              "C:/proj/Library/Baked/abc/Player.fzasset");
    EXPECT_EQ(NormalizeAssetPath(""), "");
}

/// @brief Joins an assets path onto the project root.
TEST_F(AssetPathTest, JoinsAnAssetsPathOntoTheProjectRoot)
{
    EXPECT_EQ(ToProjectAssetDiskPath("C:/proj/GreenWare", "Assets/Models/Player.fbx"),
              "C:/proj/GreenWare/Assets/Models/Player.fbx");
}

/// @brief Normalizes separators and the Assets root before resolving the path against the project directory.
TEST_F(AssetPathTest, NormalisesBeforeJoining)
{
    EXPECT_EQ(ToProjectAssetDiskPath("C:/proj/GreenWare", "assets\\Models\\Player.fbx"),
              "C:/proj/GreenWare/Assets/Models/Player.fbx");
}

/// @brief Returns the path unchanged without a project root.
TEST_F(AssetPathTest, ReturnsThePathUnchangedWithoutAProjectRoot)
{
    EXPECT_EQ(ToProjectAssetDiskPath("", "Assets/Models/Player.fbx"),
              "Assets/Models/Player.fbx");
}

/// @brief Does not join a path outside assets.
TEST_F(AssetPathTest, DoesNotJoinAPathOutsideAssets)
{
    // "Assets/" 起点でないものにプロジェクトルートを足すと、存在しない場所を指す。
    EXPECT_EQ(ToProjectAssetDiskPath("C:/proj/GreenWare", "C:/elsewhere/Player.fbx"),
              "C:/elsewhere/Player.fbx");
}

/// @brief Never strips GUID identity because its hint contains assets.
TEST_F(AssetPathTest, NeverStripsGuidIdentityBecauseItsHintContainsAssets)
{
    const std::string reference = "guid:0123456789abcdef0123456789abcdef|Assets/Original.prefab";
    EXPECT_EQ(NormalizeAssetPath(reference), reference);
}

class AssetPathGuidTest : public testkit::EngineFixture {
protected:
    void TearDown() override
    {
        asset::AssetDatabase::Shutdown();
        EngineFixture::TearDown();
    }
};

/// @brief GUID resolves moved prefab instead of old hint.
TEST_F(AssetPathGuidTest, GuidResolvesMovedPrefabInsteadOfOldHint)
{
    testkit::TempDir temp{"editor-prefab-path"};
    ASSERT_TRUE(temp.IsValid());
    const auto assets = temp.File("Assets");
    std::filesystem::create_directories(assets);
    const std::string before = temp.File("Assets/Original.prefab").generic_string();
    const std::string after = temp.File("Assets/Renamed.prefab").generic_string();
    ASSERT_TRUE(util::FileSystem::WriteText(before, "version = 1\n"));
    asset::AssetDatabase::Init(assets.generic_string());
    const auto guid = asset::AssetDatabase::TryGetGuidFromPath(before);
    ASSERT_FALSE(guid.empty());
    const std::string reference = "guid:" + guid + "|Assets/Original.prefab";
    std::filesystem::rename(before, after);
    std::filesystem::rename(before + ".meta", after + ".meta");
    asset::AssetDatabase::OnAssetMoved(before, after);

    EXPECT_EQ(ToProjectAssetDiskPath(temp.Path().generic_string(), reference), after);
}

/// @brief Missing GUID does not redirect an operation to hint.
TEST_F(AssetPathGuidTest, MissingGuidDoesNotRedirectAnOperationToHint)
{
    EXPECT_TRUE(ToProjectAssetDiskPath("C:/proj/GreenWare",
        "guid:ffffffffffffffffffffffffffffffff|Assets/Original.prefab").empty());
}

/// @brief .meta サイドカーのパスは本体パスの末尾へ連結するだけで、区切り文字と相対/絶対を変えない。
TEST(AssetSidecarPathTest, MetaSidecarPathAppendsExtensionWithoutChangingTheBasePath)
{
    EXPECT_EQ(asset::MetaSidecarPath("Assets/Textures/Logo.png"), "Assets/Textures/Logo.png.meta");
    EXPECT_EQ(asset::MetaSidecarPath("C:\\proj\\Assets\\Logo.png"), "C:\\proj\\Assets\\Logo.png.meta");
    EXPECT_EQ(asset::MetaSidecarPath("Assets/Scenes/Main.scene"), "Assets/Scenes/Main.scene.meta");
    EXPECT_EQ(asset::MetaSidecarPath("Assets/Models"), "Assets/Models.meta");
    EXPECT_EQ(asset::MetaSidecarPath(""), ".meta");
    // 既に .meta で終わっていても検査せず付ける (旧来の `path + ".meta"` と同じ)。
    EXPECT_EQ(asset::MetaSidecarPath("Assets/Logo.png.meta"), "Assets/Logo.png.meta.meta");
}

/// @brief path 版は文字列版と同じ結果を返し、元の path を変更しない。
TEST(AssetSidecarPathTest, MetaSidecarFsPathMatchesTheStringVersion)
{
    const std::filesystem::path source = std::filesystem::path("Assets") / "Textures" / "Logo.png";
    const std::filesystem::path meta = asset::MetaSidecarFsPath(source);
    EXPECT_EQ(meta.generic_string(), "Assets/Textures/Logo.png.meta");
    EXPECT_EQ(meta.generic_string(), asset::MetaSidecarPath(source.generic_string()));
    EXPECT_EQ(source.generic_string(), "Assets/Textures/Logo.png");
    EXPECT_EQ(meta.filename().generic_string(), "Logo.png.meta");
    EXPECT_EQ(meta.parent_path(), source.parent_path());
}

/// @brief Assets ディレクトリの関数は旧来の連結と同じ文字列・path を返す。
TEST(AssetSidecarPathTest, ProjectAssetsDirectoryFunctionsKeepTheLegacyShape)
{
    EXPECT_EQ(asset::ProjectAssetsDirText("C:/proj/GreenWare"), "C:/proj/GreenWare/Assets");
    EXPECT_EQ(asset::ProjectAssetsDirText(""), "/Assets");
    EXPECT_EQ(asset::ProjectAssetsDirTextOrRelative("C:/proj/GreenWare"), "C:/proj/GreenWare/Assets");
    EXPECT_EQ(asset::ProjectAssetsDirTextOrRelative(""), "Assets");
    EXPECT_EQ(asset::ProjectAssetsDirPath(std::filesystem::path("proj")).generic_string(), "proj/Assets");
    EXPECT_EQ(asset::ProjectAssetsDirPath(std::filesystem::path()).generic_string(), "Assets");
    EXPECT_EQ(asset::ProjectAssetsDirPath(std::filesystem::path("proj")),
              std::filesystem::path("proj") / "Assets");
}

/// @brief .meta の判定は末尾の拡張子だけを見る (大小文字は区別せず、実在は調べない)。
TEST(AssetSidecarPathTest, IsMetaSidecarPathLooksOnlyAtTheTrailingExtension)
{
    EXPECT_TRUE(asset::IsMetaSidecarPath("Assets/Textures/Logo.png.meta"));
    EXPECT_TRUE(asset::IsMetaSidecarPath("C:\\proj\\Assets\\Models.meta"));
    EXPECT_TRUE(asset::IsMetaSidecarPath("Logo.META"));
    EXPECT_TRUE(asset::IsMetaSidecarPath("Assets/Logo.Meta"));
    EXPECT_TRUE(asset::IsMetaSidecarPath(".meta"));
    EXPECT_TRUE(asset::IsMetaSidecarPath("Assets/Logo.meta.meta"));
    EXPECT_FALSE(asset::IsMetaSidecarPath(""));
    EXPECT_FALSE(asset::IsMetaSidecarPath("meta"));
    EXPECT_FALSE(asset::IsMetaSidecarPath("Assets/Logo.png"));
    EXPECT_FALSE(asset::IsMetaSidecarPath("Assets/Logo.metadata"));
    EXPECT_FALSE(asset::IsMetaSidecarPath("Assets/Logo.meta/Child.png"));
    EXPECT_FALSE(asset::IsMetaSidecarPath("Assets/Logo_meta"));
}

/// @brief MetaSidecarPath で付けたパスは IsMetaSidecarPath が true にし、元のパスは false にする。
TEST(AssetSidecarPathTest, IsMetaSidecarPathRecognisesWhatMetaSidecarPathProduces)
{
    const std::string source = "Assets/Textures/移動 Logo.png";
    EXPECT_FALSE(asset::IsMetaSidecarPath(source));
    EXPECT_TRUE(asset::IsMetaSidecarPath(asset::MetaSidecarPath(source)));
    // std::filesystem::path を std::string から作ると実行環境のコードページで解釈されるため、path 版は ASCII の名前で確かめる。
    const std::string asciiSource = "Assets/Textures/Logo.png";
    EXPECT_TRUE(asset::IsMetaSidecarPath(asset::MetaSidecarFsPath(std::filesystem::path(asciiSource)).generic_string()));
}

/// @brief 拡張子・ディレクトリ名の定数は既存データのファイル名と一致する。
TEST(AssetSidecarPathTest, ConstantsMatchTheOnDiskNames)
{
    EXPECT_EQ(std::string(asset::META_EXTENSION), ".meta");
    EXPECT_EQ(std::string(asset::FZASSET_EXTENSION), ".fzasset");
    EXPECT_EQ(std::string(asset::ASSETS_DIRECTORY_NAME), "Assets");
}

} /// @note namespace fbzz::tests
