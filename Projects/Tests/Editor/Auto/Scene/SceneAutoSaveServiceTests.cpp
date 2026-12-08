/// @file    SceneAutoSaveServiceTests.cpp
/// @brief   SceneAutoSaveService のオートセーブの計時 (間隔・下限・操作中の待ち・Play 中の停止) と、退避パス・生存印・クラッシュ復旧の判定を確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Scene/Persistence/SceneAutoSaveService.hpp>
#include <Core/Util/FileSystem.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
namespace fbzz::tests {
namespace {
using editor::SceneAutoSaveService;

class SceneAutoSaveServiceTests : public testkit::EditorFixture {
protected:
    void SetUp() override {
        EditorFixture::SetUp();
        AttachScene();
        Context().editScene = AttachedScene();
        Context().projectRoot = util::FileSystem::PathToUtf8(ProjectRoot());
        Context().currentScenePath = "Assets/Scenes/Main.scene";
        Context().sceneAutoSaveEnabled = true;
        Context().sceneAutoSaveIntervalSec = 120;
        Context().sceneDirty = true;
        editor::SceneAutoSaveHooks hooks;
        hooks.isSceneSaving = [this]() { return m_sceneSaving; };
        hooks.startBackgroundSave = [this](const std::string& path) {
            m_savedPaths.push_back(path);
            return true;
        };
        m_service.Bind(std::move(hooks));
    }
    void TearDown() override {
        m_play.Cancel();
        Context().playMode = nullptr;
        EditorFixture::TearDown();
    }
    /// @brief 指定したパスへ中身の無いファイルを作り、親ディレクトリも作る。
    void Touch(const std::string& path) {
        const auto filesystemPath = util::FileSystem::PathFromUtf8(path);
        std::filesystem::create_directories(filesystemPath.parent_path());
        std::ofstream stream(filesystemPath, std::ios::binary | std::ios::trunc);
        stream << "x";
    }
    SceneAutoSaveService m_service; ///< 検査対象のオートセーブ。
    editor::PlayModeController m_play; ///< Play 中の停止を確かめるための状態管理器。
    bool m_sceneSaving = false; ///< 非同期のシーン保存が進行中かどうかの擬似状態。
    std::vector<std::string> m_savedPaths; ///< startBackgroundSave へ渡された保存先の記録。
};

/// @brief 退避ファイルのパスは、プロジェクトの Library/AutoSave 配下にシーン名から決まる。
TEST_F(SceneAutoSaveServiceTests, PathsAreDerivedFromProjectRootAndSceneName) {
    EXPECT_EQ(SceneAutoSaveService::Directory(""), "");
    EXPECT_EQ(SceneAutoSaveService::Directory("C:/Proj"), "C:/Proj/Library/AutoSave");
    EXPECT_EQ(SceneAutoSaveService::ScenePath("C:/Proj", "Assets/Scenes/Main.scene"), "C:/Proj/Library/AutoSave/Main.autosave.scene");
    EXPECT_EQ(SceneAutoSaveService::ScenePath("C:/Proj", ""), "C:/Proj/Library/AutoSave/Untitled.autosave.scene");
    EXPECT_EQ(SceneAutoSaveService::ScenePath("", "Main.scene"), "");
    EXPECT_EQ(SceneAutoSaveService::SessionLockPath("C:/Proj"), "C:/Proj/Library/AutoSave/.session_active");
    EXPECT_EQ(SceneAutoSaveService::SessionLockPath(""), "");
}

/// @brief 未保存の間だけ時間を数え、残り時間を ctx へ公開する。
TEST_F(SceneAutoSaveServiceTests, CountsDownOnlyWhileSceneIsDirty) {
    m_service.Tick(Context(), 30.0f, false);
    EXPECT_FLOAT_EQ(Context().sceneAutoSaveRemainingSec, 90.0f);
    EXPECT_TRUE(m_savedPaths.empty());

    Context().sceneDirty = false;
    m_service.Tick(Context(), 30.0f, false);
    EXPECT_FLOAT_EQ(Context().sceneAutoSaveRemainingSec, -1.0f);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 0.0f);
}

/// @brief 設定が無効・編集シーンが無い・Prefab 編集中は数えず、経過もやり直す。
TEST_F(SceneAutoSaveServiceTests, DisabledWithoutSceneOrInPrefabEditResetsTimer) {
    m_service.Tick(Context(), 30.0f, false);
    ASSERT_GT(m_service.ElapsedSec(), 0.0f);

    Context().sceneAutoSaveEnabled = false;
    m_service.Tick(Context(), 1.0f, false);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 0.0f);
    EXPECT_FLOAT_EQ(Context().sceneAutoSaveRemainingSec, -1.0f);

    Context().sceneAutoSaveEnabled = true;
    m_service.Tick(Context(), 10.0f, false);
    Context().prefabEditPath = "Assets/Prefabs/A.prefab";
    m_service.Tick(Context(), 1.0f, false);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 0.0f);
    Context().prefabEditPath.clear();

    m_service.Tick(Context(), 10.0f, false);
    Context().editScene = nullptr;
    m_service.Tick(Context(), 1.0f, false);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 0.0f);
    EXPECT_TRUE(m_savedPaths.empty());
}

/// @brief 期限が来たら退避先のパスで保存を始め、タイマーを戻す。
TEST_F(SceneAutoSaveServiceTests, SavesToAutoSavePathWhenIntervalElapses) {
    m_service.Tick(Context(), 119.0f, false);
    EXPECT_TRUE(m_savedPaths.empty());

    m_service.Tick(Context(), 1.0f, false);
    ASSERT_EQ(m_savedPaths.size(), 1u);
    EXPECT_EQ(m_savedPaths.front(), SceneAutoSaveService::ScenePath(Context().projectRoot, Context().currentScenePath));
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 0.0f);
}

/// @brief 間隔が下限 (60 秒) より短く設定されていても、下限まで待つ。
TEST_F(SceneAutoSaveServiceTests, IntervalIsClampedToMinimum) {
    Context().sceneAutoSaveIntervalSec = 5;
    m_service.Tick(Context(), 59.0f, false);
    EXPECT_TRUE(m_savedPaths.empty());
    EXPECT_FLOAT_EQ(Context().sceneAutoSaveRemainingSec, 1.0f);

    m_service.Tick(Context(), 1.0f, false);
    EXPECT_EQ(m_savedPaths.size(), 1u);
}

/// @brief 期限に操作中なら保存せず待ち、手を離した最初のフレームで保存する。
TEST_F(SceneAutoSaveServiceTests, WaitsForIdleThenSaves) {
    m_service.Tick(Context(), 130.0f, true);
    EXPECT_TRUE(m_service.IsWaitingForIdle());
    EXPECT_TRUE(m_savedPaths.empty());
    EXPECT_FLOAT_EQ(Context().sceneAutoSaveRemainingSec, 0.0f);

    m_service.Tick(Context(), 0.016f, false);
    EXPECT_FALSE(m_service.IsWaitingForIdle());
    EXPECT_EQ(m_savedPaths.size(), 1u);
}

/// @brief 非同期のシーン保存が進行中は何も進めず、保存も始めない。
TEST_F(SceneAutoSaveServiceTests, DoesNothingWhileSceneSaveIsInProgress) {
    m_sceneSaving = true;
    m_service.Tick(Context(), 500.0f, false);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 0.0f);
    EXPECT_TRUE(m_savedPaths.empty());
    EXPECT_FALSE(m_service.SaveNow(Context()));
}

/// @brief Play 中は計時を止めるだけでタイマーは戻さず、Stop 後に続きから数える。
TEST_F(SceneAutoSaveServiceTests, PlayPausesCountingWithoutResettingTimer) {
    m_service.Tick(Context(), 40.0f, false);
    m_play.Play(*AttachedScene());
    ASSERT_TRUE(m_play.IsPlaying()) << m_play.Diagnostic();
    Context().playMode = &m_play;

    m_service.Tick(Context(), 40.0f, false);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 40.0f);
    EXPECT_FLOAT_EQ(Context().sceneAutoSaveRemainingSec, -1.0f);

    m_play.Cancel();
    m_service.Tick(Context(), 10.0f, false);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 50.0f);
}

/// @brief SaveNow は編集シーンが無いと書かず、書けたときだけタイマーを戻す。
TEST_F(SceneAutoSaveServiceTests, SaveNowRequiresEditSceneAndResetsTimer) {
    m_service.Tick(Context(), 30.0f, false);
    Context().editScene = nullptr;
    EXPECT_FALSE(m_service.SaveNow(Context()));
    EXPECT_TRUE(m_savedPaths.empty());

    Context().editScene = AttachedScene();
    EXPECT_TRUE(m_service.SaveNow(Context()));
    EXPECT_EQ(m_savedPaths.size(), 1u);
    EXPECT_FLOAT_EQ(m_service.ElapsedSec(), 0.0f);
}

/// @brief 生存印と退避ファイルが残り、退避が本体より新しければ復旧を提案する。
TEST_F(SceneAutoSaveServiceTests, DetectsCrashRecoveryWhenAutoSaveIsNewerThanScene) {
    const std::string lock = SceneAutoSaveService::SessionLockPath(Context().projectRoot);
    const std::string autosave = SceneAutoSaveService::ScenePath(Context().projectRoot, Context().currentScenePath);
    const std::string scene = util::FileSystem::PathToUtf8(File("Main.scene"));
    Touch(lock);
    Touch(autosave);
    Touch(scene);
    Context().currentScenePath = scene;
    const auto now = std::filesystem::file_time_type::clock::now();
    std::filesystem::last_write_time(util::FileSystem::PathFromUtf8(scene), now - std::chrono::seconds(60));
    std::filesystem::last_write_time(util::FileSystem::PathFromUtf8(autosave), now);
    const std::string expectedAutosave = SceneAutoSaveService::ScenePath(Context().projectRoot, scene);
    Touch(expectedAutosave);
    std::filesystem::last_write_time(util::FileSystem::PathFromUtf8(expectedAutosave), now);

    m_service.DetectCrashRecovery(Context());
    EXPECT_EQ(m_service.PendingRecoveryPath(), expectedAutosave);
}

/// @brief 本体を後から保存していれば、古い退避を復旧として出さない。
TEST_F(SceneAutoSaveServiceTests, IgnoresAutoSaveOlderThanScene) {
    const std::string scene = util::FileSystem::PathToUtf8(File("Main.scene"));
    Context().currentScenePath = scene;
    const std::string lock = SceneAutoSaveService::SessionLockPath(Context().projectRoot);
    const std::string autosave = SceneAutoSaveService::ScenePath(Context().projectRoot, scene);
    Touch(lock);
    Touch(autosave);
    Touch(scene);
    const auto now = std::filesystem::file_time_type::clock::now();
    std::filesystem::last_write_time(util::FileSystem::PathFromUtf8(autosave), now - std::chrono::seconds(60));
    std::filesystem::last_write_time(util::FileSystem::PathFromUtf8(scene), now);

    m_service.DetectCrashRecovery(Context());
    EXPECT_TRUE(m_service.PendingRecoveryPath().empty());
}

/// @brief 生存印が無い (正常終了した) 場合は、退避が残っていても復旧を出さない。
TEST_F(SceneAutoSaveServiceTests, IgnoresAutoSaveWithoutSessionLock) {
    Touch(SceneAutoSaveService::ScenePath(Context().projectRoot, Context().currentScenePath));
    m_service.DetectCrashRecovery(Context());
    EXPECT_TRUE(m_service.PendingRecoveryPath().empty());
}

/// @brief 生存印を書いて消すと、印と退避ファイルだけが掃除され、他のファイルは残る。
TEST_F(SceneAutoSaveServiceTests, ClearSessionLockRemovesLockAndAutoSavesOnly) {
    m_service.WriteSessionLock(Context());
    const std::string lock = SceneAutoSaveService::SessionLockPath(Context().projectRoot);
    EXPECT_TRUE(util::FileSystem::Exists(lock));

    const std::string autosave = SceneAutoSaveService::ScenePath(Context().projectRoot, Context().currentScenePath);
    const std::string other = SceneAutoSaveService::Directory(Context().projectRoot) + "/keep.txt";
    Touch(autosave);
    Touch(other);

    m_service.ClearSessionLock(Context());
    EXPECT_FALSE(util::FileSystem::Exists(lock));
    EXPECT_FALSE(util::FileSystem::Exists(autosave));
    EXPECT_TRUE(util::FileSystem::Exists(other));
}
} // namespace
} // namespace fbzz::tests
