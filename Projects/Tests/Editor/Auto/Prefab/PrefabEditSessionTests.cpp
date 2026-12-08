/// @file    PrefabEditSessionTests.cpp
/// @brief   PrefabEditSession の出入り (シーンの退避と復帰・拒否条件・保存) を、実ファイルの .prefab で確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Prefab/PrefabEditSession.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
namespace fbzz::tests {
namespace {
using editor::PrefabEditSession;

class PrefabEditSessionTests : public testkit::EditorFixture {
protected:
    void SetUp() override {
        EditorFixture::SetUp();
        AttachScene();
        Context().activeScene = AttachedScene();
        Context().editScene = AttachedScene();
        Context().projectRoot = util::FileSystem::PathToUtf8(ProjectRoot());
        Context().currentScenePath = "Assets/Scenes/Main.scene";
        Context().sceneDirty = true;
        editor::PrefabEditHooks hooks;
        hooks.rejectWhileSceneSaving = [this]() { return m_sceneSaving; };
        hooks.captureViewState = []() {};
        hooks.applyViewState = [this]() { ++m_applyViewStateCount; };
        hooks.removeEditorHiding = []() {};
        hooks.restoreEditorHiding = []() {};
        hooks.clearUndo = [this]() { ++m_clearUndoCount; };
        hooks.rebuildEditorUi = [this]() { ++m_rebuildCount; };
        hooks.updateWindowTitle = []() {};
        hooks.markSceneDirty = []() {};
        m_session.Bind(std::move(hooks));
    }
    void TearDown() override {
        m_play.Cancel();
        Context().playMode = nullptr;
        EditorFixture::TearDown();
    }
    /// @brief プロジェクト配下へ、ルートが 1 つの .prefab を書く。
    /// @return プロジェクト相対のアセットパス。
    std::string WritePrefab(const std::string& rootName) {
        const std::string relative = "Assets/Prefabs/" + rootName + ".prefab";
        const auto disk = ProjectRoot() / relative;
        std::filesystem::create_directories(disk.parent_path());
        auto prefabScene = std::make_unique<scene::Scene>();
        prefabScene->CreateGameObject(rootName);
        const auto roots = PrefabEditSession::CollectRoots(*prefabScene);
        EXPECT_TRUE(editor::PrefabSerializer::SaveSelection(*prefabScene, roots, util::FileSystem::PathToUtf8(disk)));
        return relative;
    }
    PrefabEditSession m_session; ///< 検査対象の Prefab 編集セッション。
    editor::PlayModeController m_play; ///< Play 中の拒否を確かめるための状態管理器。
    bool m_sceneSaving = false; ///< シーン保存中かどうかの擬似状態。
    int m_applyViewStateCount = 0; ///< 非表示とロックの復元が呼ばれた回数。
    int m_clearUndoCount = 0; ///< Undo 履歴の破棄が呼ばれた回数。
    int m_rebuildCount = 0; ///< 表示の作り直しが呼ばれた回数。
};

/// @brief ルートは親を持たない GameObject だけで、空のシーンには無い。
TEST_F(PrefabEditSessionTests, CollectRootsReturnsOnlyObjectsWithoutParent) {
    EXPECT_TRUE(PrefabEditSession::CollectRoots(*AttachedScene()).empty());
    AttachedScene()->CreateGameObject("A");
    AttachedScene()->CreateGameObject("B");
    EXPECT_EQ(PrefabEditSession::CollectRoots(*AttachedScene()).size(), 2u);
}

/// @brief 入ると編集面は .prefab だけになり、抜けると元のシーン・パス・未保存状態・選択が戻る。
TEST_F(PrefabEditSessionTests, EnterShowsOnlyPrefabAndExitRestoresStashedScene) {
    auto& authoring = AttachedScene()->CreateGameObject("Authoring");
    const std::string authoringGuid = authoring.instanceId;
    Context().selectedEntities = { authoring.GetID() };
    const std::string prefabPath = WritePrefab("Hero");

    m_session.Enter(Context(), prefabPath);
    EXPECT_EQ(Context().prefabEditPath, prefabPath);
    EXPECT_TRUE(Context().InPrefabEditMode());
    EXPECT_FALSE(Context().prefabEditDirty);
    EXPECT_EQ(AttachedScene()->FindByGuid(authoringGuid), nullptr);
    EXPECT_EQ(Context().selectedEntities.size(), 1u);
    EXPECT_GE(m_clearUndoCount, 1);

    Context().currentScenePath = "changed-while-editing";
    Context().sceneDirty = false;
    m_session.Exit(Context(), false);
    EXPECT_FALSE(Context().InPrefabEditMode());
    EXPECT_NE(AttachedScene()->FindByGuid(authoringGuid), nullptr);
    EXPECT_EQ(Context().currentScenePath, "Assets/Scenes/Main.scene");
    EXPECT_TRUE(Context().sceneDirty);
    EXPECT_GE(m_applyViewStateCount, 1);
    EXPECT_GE(m_rebuildCount, 2);
}

/// @brief Play 中・シーン保存中・アセットが無いときは入らず、シーンも触らない。
TEST_F(PrefabEditSessionTests, EnterIsRejectedWhilePlayingSavingOrMissingAsset) {
    auto& authoring = AttachedScene()->CreateGameObject("Authoring");
    const std::string authoringGuid = authoring.instanceId;
    const std::string prefabPath = WritePrefab("Hero");

    m_sceneSaving = true;
    m_session.Enter(Context(), prefabPath);
    EXPECT_FALSE(Context().InPrefabEditMode());
    m_sceneSaving = false;

    m_session.Enter(Context(), "Assets/Prefabs/Missing.prefab");
    EXPECT_FALSE(Context().InPrefabEditMode());
    EXPECT_NE(AttachedScene()->FindByGuid(authoringGuid), nullptr);

    m_session.Enter(Context(), "");
    EXPECT_FALSE(Context().InPrefabEditMode());

    m_play.Play(*AttachedScene());
    ASSERT_TRUE(m_play.IsPlaying()) << m_play.Diagnostic();
    Context().playMode = &m_play;
    Context().activeScene = m_play.PlayScene();
    m_session.Enter(Context(), prefabPath);
    EXPECT_FALSE(Context().InPrefabEditMode());
}

/// @brief 保存は編集面のルートを .prefab へ書き、編集中でなければ何もしない。
TEST_F(PrefabEditSessionTests, SaveWritesPrefabOnlyWhileEditing) {
    EXPECT_FALSE(m_session.Save(Context()));

    const std::string prefabPath = WritePrefab("Hero");
    m_session.Enter(Context(), prefabPath);
    ASSERT_TRUE(Context().InPrefabEditMode());
    Context().prefabEditDirty = true;
    const auto disk = ProjectRoot() / prefabPath;
    std::filesystem::remove(disk);
    EXPECT_TRUE(m_session.Save(Context()));
    EXPECT_FALSE(Context().prefabEditDirty);
    EXPECT_TRUE(std::filesystem::exists(disk));

    m_session.Exit(Context(), false);
    EXPECT_FALSE(m_session.Save(Context()));
}

/// @brief 編集中でなければ Exit は何もしない。
TEST_F(PrefabEditSessionTests, ExitWithoutEditingDoesNothing) {
    auto& authoring = AttachedScene()->CreateGameObject("Authoring");
    const std::string authoringGuid = authoring.instanceId;
    m_session.Exit(Context(), true);
    EXPECT_NE(AttachedScene()->FindByGuid(authoringGuid), nullptr);
    EXPECT_EQ(m_clearUndoCount, 0);
}
} // namespace
} // namespace fbzz::tests
