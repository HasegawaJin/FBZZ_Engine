/// @file    SceneDocumentServiceTests.cpp
/// @brief   SceneDocumentService の保存と読み直しの往復、未保存状態の遷移、外部書き込みの検出を、実ファイルのシーンで確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Scene/Persistence/SceneDocumentService.hpp>
#include <Editor/Scene/Persistence/SceneIO.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <chrono>
#include <filesystem>
#include <string>
namespace fbzz::tests {
namespace {
using editor::SceneDocumentService;

class SceneDocumentServiceTests : public testkit::EditorFixture {
protected:
    void SetUp() override {
        EditorFixture::SetUp();
        AttachScene();
        Context().activeScene = AttachedScene();
        Context().editScene = AttachedScene();
        Context().projectRoot = util::FileSystem::PathToUtf8(ProjectRoot());
        Context().undoStack = &m_undo;
        editor::SceneIO::SetProjectRoot(Context().projectRoot);
        editor::SceneIO::SetEditorSceneState(&Context().editorSceneState);
        editor::SceneDocumentHooks hooks;
        hooks.ctx = &Context();
        hooks.undoStack = &m_undo;
        hooks.settings = &m_settings;
        hooks.sceneSaved = [this]() { ++m_sceneSavedCount; };
        m_service.Bind(std::move(hooks));
    }
    void TearDown() override {
        editor::SceneIO::SetEditorSceneState(nullptr);
        EditorFixture::TearDown();
    }
    /// @return プロジェクト配下に置くシーンファイルの UTF-8 パス。親ディレクトリも作る。
    std::string ScenePath(const std::string& name) {
        const auto disk = ProjectRoot() / "Assets" / "Scenes" / (name + ".scene");
        std::filesystem::create_directories(disk.parent_path());
        return util::FileSystem::PathToUtf8(disk);
    }
    /// @return 編集シーンの GameObject の数。
    std::size_t CountObjects() {
        std::size_t count = 0;
        for (const auto& gameObject : AttachedScene()->GameObjects()) {
            (void)gameObject;
            ++count;
        }
        return count;
    }
    SceneDocumentService m_service; ///< 検査対象のシーン文書サービス。
    editor::UndoStack m_undo; ///< 編集側の Undo 履歴。
    editor::EditorSettings m_settings; ///< 最後に開いたシーンと Recent の書き込み先。
    int m_sceneSavedCount = 0; ///< 保存に連動する処理が呼ばれた回数。
};

/// @brief 保存するとファイルができ、シーンパス・設定・未保存状態が揃って更新される。
TEST_F(SceneDocumentServiceTests, SaveScenePathWritesFileAndUpdatesDocumentState) {
    const std::string path = ScenePath("Saved");
    AttachedScene()->CreateGameObject("Alpha");
    m_service.MarkSceneDirty();
    EXPECT_TRUE(Context().sceneDirty);

    EXPECT_TRUE(m_service.SaveScenePath(path));

    EXPECT_TRUE(std::filesystem::exists(util::FileSystem::PathFromUtf8(path)));
    EXPECT_EQ(Context().currentScenePath, path);
    EXPECT_EQ(m_settings.sceneFile.lastPath, path);
    ASSERT_FALSE(m_settings.sceneFile.recent.empty());
    EXPECT_EQ(m_settings.sceneFile.recent.front(), path);
    EXPECT_FALSE(Context().sceneDirty);
    EXPECT_FALSE(m_service.IsSaving());
    EXPECT_EQ(m_sceneSavedCount, 1);
}

/// @brief 保存したシーンを空にしてから開き直すと、オブジェクトが戻り、未保存状態は消える。
TEST_F(SceneDocumentServiceTests, SavedSceneRoundTripsThroughOpenScenePath) {
    const std::string path = ScenePath("RoundTrip");
    AttachedScene()->CreateGameObject("Alpha");
    AttachedScene()->CreateGameObject("Beta");
    ASSERT_TRUE(m_service.SaveScenePath(path));

    AttachedScene()->Clear();
    EXPECT_EQ(CountObjects(), 0u);
    m_service.MarkSceneDirty();

    EXPECT_TRUE(m_service.OpenScenePath(path));
    EXPECT_EQ(CountObjects(), 2u);
    EXPECT_FALSE(Context().sceneDirty);
    EXPECT_EQ(Context().currentScenePath, path);
}

/// @brief 存在しないシーンは開けず、現在のシーンパスを変えない。
TEST_F(SceneDocumentServiceTests, OpenScenePathFailureKeepsCurrentDocument) {
    const std::string saved = ScenePath("Keep");
    ASSERT_TRUE(m_service.SaveScenePath(saved));

    EXPECT_FALSE(m_service.OpenScenePath(ScenePath("Missing")));
    EXPECT_EQ(Context().currentScenePath, saved);
}

/// @brief 保存の後に別の者がファイルを書くと検出し、上書き保存は断る。読み直すと検出は消える。
TEST_F(SceneDocumentServiceTests, ExternalWriteIsDetectedAndBlocksOverwrite) {
    const std::string path = ScenePath("External");
    AttachedScene()->CreateGameObject("Alpha");
    ASSERT_TRUE(m_service.SaveScenePath(path));
    EXPECT_FALSE(m_service.IsStaleOnDisk());

    const auto disk = util::FileSystem::PathFromUtf8(path);
    std::filesystem::last_write_time(disk, std::filesystem::last_write_time(disk) + std::chrono::seconds(5));
    EXPECT_TRUE(m_service.IsStaleOnDisk());
    EXPECT_FALSE(m_service.SaveScenePath(path));
    EXPECT_EQ(m_sceneSavedCount, 1);

    EXPECT_TRUE(m_service.ReloadFromDisk());
    EXPECT_FALSE(m_service.IsStaleOnDisk());
}

/// @brief 新規シーンは中身とシーンパスを空にし、未保存状態にもしない。
TEST_F(SceneDocumentServiceTests, NewSceneClearsContentAndPath) {
    const std::string path = ScenePath("ToClear");
    AttachedScene()->CreateGameObject("Alpha");
    ASSERT_TRUE(m_service.SaveScenePath(path));

    m_service.NewScene();

    EXPECT_EQ(CountObjects(), 0u);
    EXPECT_TRUE(Context().currentScenePath.empty());
    EXPECT_TRUE(m_settings.sceneFile.lastPath.empty());
    EXPECT_FALSE(Context().sceneDirty);
}

/// @brief 保存先の無い SaveScenePath は何もせず失敗する。
TEST_F(SceneDocumentServiceTests, SaveScenePathRejectsEmptyPath) {
    EXPECT_FALSE(m_service.SaveScenePath(""));
    EXPECT_EQ(m_sceneSavedCount, 0);
}

} // namespace
} // namespace fbzz::tests
