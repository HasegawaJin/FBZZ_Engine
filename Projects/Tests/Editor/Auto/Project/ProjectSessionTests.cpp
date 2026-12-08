/// @file    ProjectSessionTests.cpp
/// @brief   ProjectSession の開く前の拒否 (状態が変わらないこと)・閉じる・起動シーンの選び方・ビルド情報の読み込みを、一時プロジェクトで確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/Play/StandalonePlaySession.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/Project/ProjectSession.hpp>
#include <Editor/Scene/Persistence/SceneDocumentService.hpp>
#include <Core/Util/FileSystem.hpp>
#include <filesystem>
#include <fstream>
#include <string>
namespace fbzz::tests {
namespace {
using editor::ProjectSession;

class ProjectSessionTests : public testkit::EditorFixture {
protected:
    void SetUp() override {
        EditorFixture::SetUp();
        editor::ProjectSessionHooks hooks;
        hooks.ctx = &Context();
        hooks.settings = &m_settings;
        hooks.standalonePlay = &m_standalonePlay;
        hooks.packageBuild = &m_packageBuild;
        hooks.sceneDocument = &m_document;
        hooks.applyEditorSettings = []() {};
        hooks.setAssetBrowserRoots = [this](const std::string&) { ++m_rootsAssigned; };
        hooks.loadPanelSettings = []() {};
        m_session.Bind(std::move(hooks));
    }
    /// @brief 親ディレクトリも作って、指定した相対パスへ文字列を書く。
    /// @return 書いたファイルの UTF-8 パス。
    std::string WriteProjectFile(const std::string& relative, const std::string& text) {
        const auto disk = ProjectRoot() / relative;
        std::filesystem::create_directories(disk.parent_path());
        std::ofstream stream(disk, std::ios::binary | std::ios::trunc);
        stream << text;
        return util::FileSystem::PathToUtf8(disk);
    }
    ProjectSession m_session; ///< 検査対象のプロジェクトセッション。
    editor::EditorSettings m_settings; ///< 読み込み先の設定。
    editor::StandalonePlaySession m_standalonePlay; ///< 切り替え前に止める Play (何も動いていない)。
    editor::PackageBuildService m_packageBuild; ///< 切り替え前に取り消す配布ビルド (何も動いていない)。
    editor::SceneDocumentService m_document; ///< 保存中の拒否の問い合わせ先 (保存は始めない)。
    int m_rootsAssigned = 0; ///< Asset Browser へルートを配った回数。
};

/// @brief 編集シーンが無いと開けず、プロジェクトの状態は何も書き換わらない。
TEST_F(ProjectSessionTests, OpenWithoutActiveSceneFailsAndKeepsState) {
    Context().activeScene = nullptr;
    const std::string root = util::FileSystem::PathToUtf8(ProjectRoot());

    EXPECT_FALSE(m_session.Open(root, "", ""));

    EXPECT_TRUE(Context().projectRoot.empty());
    EXPECT_EQ(m_session.ManagedScripts(), nullptr);
    EXPECT_TRUE(m_session.ImGuiIniPath().empty());
    EXPECT_EQ(m_rootsAssigned, 0);
}

/// @brief モデル変換が動いている間は切り替えを断り、状態を変えない。
TEST_F(ProjectSessionTests, OpenWaitsWhileModelImportIsBusy) {
    AttachScene();
    Context().activeScene = AttachedScene();
    Context().modelImportBusy = []() { return true; };
    const std::string root = util::FileSystem::PathToUtf8(ProjectRoot());

    EXPECT_FALSE(m_session.Open(root, "", ""));

    EXPECT_TRUE(Context().projectRoot.empty());
    EXPECT_EQ(m_rootsAssigned, 0);
}

/// @brief 閉じると C# 管理スクリプトを EditorContext から外す。開いていなくても何度でも呼べる。
TEST_F(ProjectSessionTests, CloseClearsContextAndIsIdempotent) {
    Context().managedBuildBusy = true;

    m_session.Close();
    m_session.Close();

    EXPECT_EQ(Context().managedScripts, nullptr);
    EXPECT_FALSE(Context().managedBuildBusy);
    EXPECT_EQ(m_session.ManagedScripts(), nullptr);
}

/// @brief 前回のシーンがプロジェクト内に実在すれば、指定より優先して開く。
TEST_F(ProjectSessionTests, ChooseInitialScenePrefersExistingLastScene) {
    const std::string root = util::FileSystem::PathToUtf8(ProjectRoot());
    const std::string last = WriteProjectFile("Assets/Scenes/Last.scene", "x");

    const std::string chosen = ProjectSession::ChooseInitialScene(root, "Requested.scene", "Assets/Scenes/Last.scene", "");

    EXPECT_TRUE(util::FileSystem::SamePathText(chosen, last));
}

/// @brief 前回のシーンが無ければ指定を使い、指定も無ければ開始シーンを使う。何も無ければ空。
TEST_F(ProjectSessionTests, ChooseInitialSceneFallsBackToRequestedThenStartScene) {
    const std::string root = util::FileSystem::PathToUtf8(ProjectRoot());

    EXPECT_EQ(ProjectSession::ChooseInitialScene(root, "Requested.scene", "Assets/Scenes/Gone.scene", "Assets/Start.scene"),
              "Requested.scene");

    const std::string start = util::FileSystem::PathToUtf8(
        util::FileSystem::MakeAbsolute(ProjectRoot() / "Assets/Start.scene"));
    const std::string chosen = ProjectSession::ChooseInitialScene(root, "", "", "Assets/Start.scene");
    EXPECT_TRUE(util::FileSystem::SamePathText(chosen, start));

    EXPECT_TRUE(ProjectSession::ChooseInitialScene(root, "", "", "").empty());
}

/// @brief .fbzz_proj が無ければビルド先は空で、Standalone のターゲット名は既定になる。
TEST_F(ProjectSessionTests, LoadBuildMetadataUsesDefaultsWithoutProjectFile) {
    Context().projectRoot = util::FileSystem::PathToUtf8(ProjectRoot());

    ProjectSession::LoadBuildMetadata(Context(), "C:/Sdk");

    EXPECT_EQ(Context().engineRoot, util::FileSystem::PathToUtf8(std::filesystem::path("C:/Sdk")));
    EXPECT_TRUE(Context().projectBuildRoot.empty());
    EXPECT_EQ(Context().standaloneTargetName, "SandboxStandalone");
}

/// @brief .fbzz_proj のビルド先とターゲット名を読む。相対のビルド先はプロジェクトルート基準で、未展開の {{ }} は無視する。
TEST_F(ProjectSessionTests, LoadBuildMetadataReadsProjectFile) {
    WriteProjectFile(".fbzz_proj",
        "[project]\n"
        "build_root = \"Build\"\n"
        "target_name = \"Game\"\n");
    Context().projectRoot = util::FileSystem::PathToUtf8(ProjectRoot());

    ProjectSession::LoadBuildMetadata(Context(), "C:/Sdk");

    const std::string expectedBuildRoot = util::FileSystem::PathToUtf8((ProjectRoot() / "Build").lexically_normal());
    EXPECT_EQ(Context().projectBuildRoot, expectedBuildRoot);
    EXPECT_EQ(Context().projectTargetName, "Game");
    EXPECT_EQ(Context().standaloneTargetName, "GameStandalone");

    WriteProjectFile(".fbzz_proj",
        "[project]\n"
        "build_root = \"{{BUILD}}\"\n"
        "target_name = \"{{NAME}}\"\n");
    Context().projectBuildRoot.clear();
    Context().standaloneTargetName.clear();

    ProjectSession::LoadBuildMetadata(Context(), "C:/Sdk");

    EXPECT_TRUE(Context().projectBuildRoot.empty());
    EXPECT_EQ(Context().standaloneTargetName, "SandboxStandalone");
}

} // namespace
} // namespace fbzz::tests
