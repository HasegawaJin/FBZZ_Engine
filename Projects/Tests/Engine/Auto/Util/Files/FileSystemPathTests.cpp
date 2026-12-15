/// @file    FileSystemPathTests.cpp
/// @brief   パス文字列ユーティリティ (区切りの正規化・同一判定・配下判定・分解) の契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-08

/// @note Editor / AssetBrowser / シリアライザは «同じアセットか» をこの文字列比較だけで決める。
/// @note 区切りや大文字小文字の扱いがずれると、同じファイルが 2 つの参照として流通し、
/// @note 片方だけリロードされる・片方だけ保存される、という形で出る。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>

#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PackageUserData.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Project/ProjectResolver.hpp>
#include <initializer_list>
#include <utility>

namespace fbzz::tests {

namespace path_util = util::path_util;

class FileSystemPathTest : public testkit::EngineFixture {};

namespace {

/// @brief 一時領域に配布物の前提を作り、用意できなかったファイルを診断に残す。
/// @param[in] temp テストが所有する一時領域。
/// @param[in] files 一時領域からの相対パスと内容。
/// @return 最初の作成失敗を含む判定結果。
::testing::AssertionResult WritePackageFiles(const testkit::TempDir& temp,
    std::initializer_list<std::pair<const char*, const char*>> files)
{
    if (!temp.IsValid()) {
        return ::testing::AssertionFailure() << "Temporary directory unavailable";
    }
    for (const auto& [relative, contents] : files) {
        const auto path = temp.File(relative);
        if (!util::dir_util::EnsureParentDirectory(path) || !util::file_io::WriteText(path, contents)) {
            return ::testing::AssertionFailure() << "Failed to create " << path;
        }
    }
    return ::testing::AssertionSuccess();
}

/// @brief 読み込み失敗と、コピーされた値の不一致を区別する。
void ExpectFileContents(const std::filesystem::path& path, const char* expected)
{
    std::string contents;
    ASSERT_TRUE(util::file_io::ReadText(path, contents)) << path;
    EXPECT_EQ(contents, expected) << path;
}

/// @brief 配布先から独立したプロジェクト別の保存領域と書き込み用フォルダーを検証する。
void ExpectUserProfile(const std::filesystem::path& package, const std::filesystem::path& local, const char* id)
{
    const auto profile = util::package_user_data::Prepare(package, local, id);
    ASSERT_EQ(profile, local / "FBZZ" / id) << package;
    EXPECT_TRUE(util::dir_util::IsDirectory(path_util::ToUtf8(profile / "Logs"))) << profile;
    EXPECT_TRUE(util::dir_util::IsDirectory(path_util::ToUtf8(profile / "Cache"))) << profile;
}

/// @brief 保存先の拒否時に入力値と誤って受理したディレクトリを表示する。
void ExpectRejectedProfile(const std::filesystem::path& package, const std::filesystem::path& local, const char* id)
{
    const auto profile = util::package_user_data::Prepare(package, local, id);
    EXPECT_TRUE(profile.empty()) << "id='" << id << "', local=" << local << ", result=" << profile;
}

} // namespace

/// @brief 開発版と Flat は従来の探索を保ち、壊れた Structured は出力先の上位にある開発プロジェクトを起動しない。
TEST_F(FileSystemPathTest, StopsStandaloneDiscoveryAtIncompleteStructuredPackage)
{
    testkit::TempDir temp("runtime-project");
    ASSERT_TRUE(WritePackageFiles(temp, {
        {".fbzz_proj", "source"},
        {"Builds/Flat/.fbzz_proj", "flat"},
        {"Binaries/Release/FormulaStandalone.exe", "fixture"},
        {"Builds/Test/Data/Binaries/Win64/GameRuntime.exe", "fixture"},
    }));

    // 同じ開発プロジェクト内に三つの実行形式を置き、上位探索を止める場所を比較する。
    const std::pair<const char*, std::filesystem::path> cases[] = {
        {"Builds/Flat", temp.File("Builds/Flat")},
        {"Binaries/Release", temp.Path()},
        {"Builds/Test/Data/Binaries/Win64", {}},
    };
    for (const auto& [directory, expected] : cases) {
        EXPECT_EQ(ProjectResolver::FindStandaloneRoot(temp.File(directory)), expected) << directory;
    }
}

/// @brief 旧配布の進行と設定を個別に移し、ゲーム更新後もユーザーの新しい値を残す。
TEST_F(FileSystemPathTest, PackageUserDataMigratesOnceWithoutReplacingProgress)
{
    testkit::TempDir temp("package-users");
    ASSERT_TRUE(WritePackageFiles(temp, {
        {"Game/Saves/save0.toml", "car = 27"},
        {"Game/Config/settings.toml", "volume = 5"},
    }));
    const auto package = temp.File("Game");
    const auto local = temp.File("Local");
    const auto profile = util::package_user_data::Prepare(package, local, "formula");
    ASSERT_EQ(profile, local / "FBZZ/formula");
    ExpectFileContents(profile / "Saves/save0.toml", "car = 27");
    ExpectFileContents(profile / "Config/settings.toml", "volume = 5");

    // 再起動時、更新した進行も移行元も書き換えない。
    ASSERT_TRUE(util::file_io::WriteText(profile / "Saves/save0.toml", "car = 8"));
    ExpectUserProfile(package, local, "formula");
    ExpectFileContents(profile / "Saves/save0.toml", "car = 8");
    ExpectFileContents(package / "Saves/save0.toml", "car = 27");
}

/// @brief 配布先が変わっても同一 ID の進行だけを引き継ぎ、別ゲームのユーザー領域は分離する。
TEST_F(FileSystemPathTest, PackageUserDataFollowsProjectIdAcrossInstalls)
{
    testkit::TempDir temp("package-update");
    ASSERT_TRUE(WritePackageFiles(temp, {{"Game/Saves/save0.toml", "car = 8"}}));
    const auto local = temp.File("Local");
    ExpectUserProfile(temp.File("Game"), local, "formula");
    const auto updated = temp.File("Updated");
    ASSERT_TRUE(util::dir_util::EnsureDirectory(updated));
    ExpectUserProfile(updated, local, "formula");
    ExpectFileContents(local / "FBZZ/formula/Saves/save0.toml", "car = 8");
    ExpectUserProfile(updated, local, "formula-two");
    EXPECT_FALSE(util::file_io::Exists(local / "FBZZ/formula-two/Saves/save0.toml"));
}

/// @brief 不正な ID や相対の保存先からゲーム配布先へ書き戻さない。
TEST_F(FileSystemPathTest, PackageUserDataRejectsInvalidLocationBeforeWriting)
{
    testkit::TempDir temp("package-invalid");
    ASSERT_TRUE(temp.IsValid());
    const auto local = temp.File("Local");
    for (const auto* id : {"", ".", "..", "../escape", "COM2.txt", "name.", "a:b", "id/other"}) {
        ExpectRejectedProfile(temp.Path(), local, id);
    }
    ExpectRejectedProfile(temp.Path(), "relative", "formula");
    EXPECT_FALSE(util::file_io::Exists(local));
}

/// @name 分解

/// @brief Extension includes the dot.
TEST_F(FileSystemPathTest, ExtensionIncludesTheDot)
{
    EXPECT_EQ(path_util::GetExtension("Assets/Scenes/Main.scene"), ".scene");
    EXPECT_EQ(path_util::GetExtension("Main.scene"), ".scene");
}

/// @brief Extension is empty when there is no dot.
TEST_F(FileSystemPathTest, ExtensionIsEmptyWhenThereIsNoDot)
{
    EXPECT_EQ(path_util::GetExtension("Assets/Scenes/LICENSE"), "");
}

/// @brief Extension takes the last dot.
TEST_F(FileSystemPathTest, ExtensionTakesTheLastDot)
{
    EXPECT_EQ(path_util::GetExtension("Assets/Player.generated.hpp"), ".hpp");
}

/// @brief Filename accepts both separators.
TEST_F(FileSystemPathTest, FilenameAcceptsBothSeparators)
{
    EXPECT_EQ(path_util::GetFilename("Assets/Scenes/Main.scene"), "Main.scene");
    EXPECT_EQ(path_util::GetFilename("Assets\\Scenes\\Main.scene"), "Main.scene");
}

/// @brief Filename of a bare name is the name itself.
TEST_F(FileSystemPathTest, FilenameOfABareNameIsTheNameItself)
{
    EXPECT_EQ(path_util::GetFilename("Main.scene"), "Main.scene");
}

/// @brief Directory keeps the trailing separator.
TEST_F(FileSystemPathTest, DirectoryKeepsTheTrailingSeparator)
{
    // 呼び出し側は連結して使う。末尾を落とすと "Assets/ScenesMain.scene" になる。
    EXPECT_EQ(path_util::GetDirectory("Assets/Scenes/Main.scene"), "Assets/Scenes/");
    EXPECT_EQ(path_util::GetDirectory("Assets\\Scenes\\Main.scene"), "Assets\\Scenes\\");
}

/// @brief Directory is empty for a bare name.
TEST_F(FileSystemPathTest, DirectoryIsEmptyForABareName)
{
    EXPECT_EQ(path_util::GetDirectory("Main.scene"), "");
}

/// @name 区切りの正規化

/// @brief Normalises backslashes to forward slashes.
TEST_F(FileSystemPathTest, NormalisesBackslashesToForwardSlashes)
{
    EXPECT_EQ(path_util::NormalizePathSeparators("Assets\\Scenes\\Main.scene"),
              "Assets/Scenes/Main.scene");
}

/// @brief Trims trailing slashes by default.
TEST_F(FileSystemPathTest, TrimsTrailingSlashesByDefault)
{
    EXPECT_EQ(path_util::NormalizePathSeparators("Assets/Scenes///"), "Assets/Scenes");
}

/// @brief Keeps trailing slashes when asked.
TEST_F(FileSystemPathTest, KeepsTrailingSlashesWhenAsked)
{
    // ルート表現 (`"<proj>/Assets/"`) は末尾のスラッシュ込みで意味を持つ。
    EXPECT_EQ(path_util::NormalizePathSeparators("Assets/Scenes/", false), "Assets/Scenes/");
}

/// @brief Keeps a lone slash.
TEST_F(FileSystemPathTest, KeepsALoneSlash)
{
    EXPECT_EQ(path_util::NormalizePathSeparators("/"), "/");
}

/// @brief Normalisation is idempotent.
TEST_F(FileSystemPathTest, NormalisationIsIdempotent)
{
    const std::string once = path_util::NormalizePathSeparators("Assets\\Scenes\\");

    EXPECT_EQ(path_util::NormalizePathSeparators(once), once);
}

/// @name 同一判定

/// @brief Same path ignores separator style and case.
TEST_F(FileSystemPathTest, SamePathIgnoresSeparatorStyleAndCase)
{
    // Windows のパスは大文字小文字を区別しない。同じ実体を別参照にしない。
    EXPECT_TRUE(path_util::SamePathText("Assets/Scenes/Main.scene",
                                         "assets\\scenes\\MAIN.SCENE"));
}

/// @brief Same path ignores a trailing slash.
TEST_F(FileSystemPathTest, SamePathIgnoresATrailingSlash)
{
    EXPECT_TRUE(path_util::SamePathText("Assets/Scenes/", "Assets/Scenes"));
}

/// @brief Untrimmed comparison keeps the final separator significant.
TEST_F(FileSystemPathTest, UntrimmedComparisonKeepsTheFinalSeparatorSignificant)
{
    EXPECT_TRUE(path_util::SamePathText("Assets/Scenes/", "assets\\scenes\\", false));
    EXPECT_FALSE(path_util::SamePathText("Assets/Scenes/", "Assets/Scenes", false));
    EXPECT_TRUE(path_util::SamePathText("/", "\\", true));
    EXPECT_FALSE(path_util::SamePathText("/", "", true));
}

/// @brief Same path uses only the borrowed slice.
TEST_F(FileSystemPathTest, SamePathUsesOnlyTheBorrowedSlice)
{
    const std::string_view left = "Assets/Scenes/Main.scene/unused";
    const std::string_view right = "assets\\scenes\\MAIN.SCENE-other";
    const auto length = std::string_view("Assets/Scenes/Main.scene").size();
    EXPECT_TRUE(path_util::SamePathText(left.substr(0, length), right.substr(0, length), false));
    EXPECT_FALSE(path_util::SamePathText(left, right, false));
    EXPECT_TRUE(path_util::SamePathText(std::string_view{}, std::string_view{}, false));
}

/// @brief Same path rejects different files.
TEST_F(FileSystemPathTest, SamePathRejectsDifferentFiles)
{
    EXPECT_FALSE(path_util::SamePathText("Assets/Scenes/Main.scene",
                                          "Assets/Scenes/Title.scene"));
}

/// @name 配下判定

/// @brief Child path accepts the root itself.
TEST_F(FileSystemPathTest, ChildPathAcceptsTheRootItself)
{
    EXPECT_TRUE(path_util::IsChildPathText("Assets/Scenes", "Assets/Scenes"));
}

/// @brief Child path accepts nested paths.
TEST_F(FileSystemPathTest, ChildPathAcceptsNestedPaths)
{
    EXPECT_TRUE(path_util::IsChildPathText("Assets/Scenes/Stage/Main.scene", "Assets"));
    EXPECT_TRUE(path_util::IsChildPathText("assets\\scenes\\main.scene", "Assets/Scenes"));
}

/// @brief Child path rejects a sibling with a shared prefix.
TEST_F(FileSystemPathTest, ChildPathRejectsASiblingWithASharedPrefix)
{
    // "Assets/Scenes2" は "Assets/Scenes" の配下ではない。素の前方一致だと通ってしまう。
    EXPECT_FALSE(path_util::IsChildPathText("Assets/Scenes2/Main.scene", "Assets/Scenes"));
}

/// @brief Child path rejects anything when the root is empty.
TEST_F(FileSystemPathTest, ChildPathRejectsAnythingWhenTheRootIsEmpty)
{
    // 空ルートを «全部が配下» と解釈すると、マウント外のファイルまで書き込み対象になる。
    EXPECT_FALSE(path_util::IsChildPathText("Assets/Scenes/Main.scene", ""));
}

/// @brief Child path rejects a parent directory.
TEST_F(FileSystemPathTest, ChildPathRejectsAParentDirectory)
{
    EXPECT_FALSE(path_util::IsChildPathText("Assets", "Assets/Scenes"));
}

} /// @note namespace fbzz::tests
