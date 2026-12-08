/// @file    ProjectSettingsAutoSaveTests.cpp
/// @brief   ProjectSettingsAutoSave の変化検出・待ち時間・保存要求・失敗時の再試行抑止を確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Project/ProjectSettingsAutoSave.hpp>
#include <Core/Util/FileSystem.hpp>
#include <filesystem>
#include <string>
namespace fbzz::tests {
namespace {
using editor::EditorContext;
using editor::ProjectSettingsAutoSave;

class ProjectSettingsAutoSaveTests : public testkit::EditorFixture {
protected:
    void SetUp() override {
        EditorFixture::SetUp();
        m_path = util::FileSystem::PathToUtf8(File("ProjectSettings.toml"));
        m_autoSave.SetPath(m_path);
        m_autoSave.CaptureBaseline(Context());
    }
    /// @brief 保存対象の値を 1 つ書き換え、TOML が変わった状態にする。
    void ChangeSettings() {
        Context().projectSettings.app.targetFps += 7;
    }
    /// @brief ポーリング間隔ぶんの dt を n 回進める。
    void TickPolls(int count, bool anyItemActive = false) {
        for (int index = 0; index < count; ++index) {
            m_autoSave.Tick(Context(), ProjectSettingsAutoSave::POLL_INTERVAL_SEC, anyItemActive);
        }
    }
    ProjectSettingsAutoSave m_autoSave; ///< 検査対象の自動保存。
    std::string m_path; ///< テスト用の保存先。
};

/// @brief 基準を採った直後は Saved で、変化が無ければいくら進めても書かない。
TEST_F(ProjectSettingsAutoSaveTests, BaselineIsSavedAndUnchangedSettingsAreNeverWritten) {
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Saved);
    TickPolls(20);
    EXPECT_FALSE(util::FileSystem::Exists(m_path));
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Saved);
}

/// @brief 保存先が未設定なら、保存も自動保存も何もしない。
TEST_F(ProjectSettingsAutoSaveTests, WithoutPathNothingIsWritten) {
    ProjectSettingsAutoSave unbound;
    ChangeSettings();
    EXPECT_FALSE(unbound.SaveNow(Context()));
    unbound.Tick(Context(), 10.0f, false);
    EXPECT_FALSE(util::FileSystem::Exists(m_path));
}

/// @brief 変化を見つけたら Pending にし、変化が止まって待ち時間を過ぎてから書く。
TEST_F(ProjectSettingsAutoSaveTests, ChangeBecomesPendingThenIsWrittenAfterIdleDelay) {
    ChangeSettings();
    TickPolls(1);
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Pending);
    EXPECT_FALSE(util::FileSystem::Exists(m_path));

    TickPolls(5);
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Saved);
    EXPECT_TRUE(util::FileSystem::Exists(m_path));
    EXPECT_FALSE(Context().projectSettingsSavedClock.empty());
}

/// @brief ウィジェットを掴んでいる間は書かず、離してから待ちを数え直す。
TEST_F(ProjectSettingsAutoSaveTests, HoldingAWidgetDefersTheWrite) {
    ChangeSettings();
    TickPolls(12, true);
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Pending);
    EXPECT_FALSE(util::FileSystem::Exists(m_path));

    TickPolls(2);
    EXPECT_FALSE(util::FileSystem::Exists(m_path));
    TickPolls(3);
    EXPECT_TRUE(util::FileSystem::Exists(m_path));
}

/// @brief 値が動き続けている間は待ち時間が延び、保存済みの内容へ戻れば Saved に戻る。
TEST_F(ProjectSettingsAutoSaveTests, MovingValuesExtendWaitAndRevertReturnsToSaved) {
    const int original = Context().projectSettings.app.targetFps;
    ChangeSettings();
    TickPolls(1);
    ASSERT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Pending);

    Context().projectSettings.app.targetFps = original;
    TickPolls(1);
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Saved);
    TickPolls(10);
    EXPECT_FALSE(util::FileSystem::Exists(m_path));
}

/// @brief 保存要求は待ち時間を待たずに、その場で書く。
TEST_F(ProjectSettingsAutoSaveTests, SaveRequestWritesImmediately) {
    ChangeSettings();
    Context().requests.Post(editor::request::SaveProjectSettings{});
    m_autoSave.Tick(Context(), 0.0f, false);
    EXPECT_TRUE(util::FileSystem::Exists(m_path));
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Saved);
}

/// @brief 書けなかったときは Failed になり、同じ内容のままでは自動で再試行しない。
TEST_F(ProjectSettingsAutoSaveTests, FailedWriteIsNotRetriedForUnchangedContent) {
    const auto blocker = File("blocker");
    util::FileSystem::WriteText(util::FileSystem::PathToUtf8(blocker), "file");
    m_autoSave.SetPath(util::FileSystem::PathToUtf8(blocker / "ProjectSettings.toml"));
    ChangeSettings();
    EXPECT_FALSE(m_autoSave.SaveNow(Context()));
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Failed);

    TickPolls(10);
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Failed);

    ChangeSettings();
    TickPolls(1);
    EXPECT_EQ(Context().projectSettingsSaveState, EditorContext::SettingsSaveState::Pending);
}
} // namespace
} // namespace fbzz::tests
