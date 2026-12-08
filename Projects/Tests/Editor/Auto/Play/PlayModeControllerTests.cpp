/// @file    PlayModeControllerTests.cpp
/// @brief   PlayModeController の状態遷移 (Editor / Playing / Paused と停止予約) と、Editor 協調用の状態の初期値を確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Scene/Runtime/ProjectRuntime.hpp>
#include <Engine/Scene/Scene.hpp>
namespace fbzz::tests {
namespace {
class PlayModeControllerTests : public testkit::EditorFixture {
protected:
    void SetUp() override {
        EditorFixture::SetUp();
        AttachScene();
    }
    void TearDown() override {
        m_play.Cancel();
        EditorFixture::TearDown();
    }
    /// @brief Play を開始し、Playing になるまでを確かめる。
    void StartPlaying() {
        m_play.Play(*AttachedScene());
        ASSERT_TRUE(m_play.IsPlaying()) << m_play.Diagnostic();
    }
    editor::PlayModeController m_play; ///< 検査対象の Play 状態管理器。
};

/// @brief 生成直後は Editor 状態で、Play 用の資源も停止予約も持たない。
TEST_F(PlayModeControllerTests, StartsInEditorStateWithoutPlayResources) {
    EXPECT_EQ(m_play.GetState(), editor::PlayState::Editor);
    EXPECT_TRUE(m_play.IsInEditor());
    EXPECT_FALSE(m_play.IsPlaying());
    EXPECT_FALSE(m_play.IsPaused());
    EXPECT_FALSE(m_play.HasPendingRestore());
    EXPECT_EQ(m_play.PlayScene(), nullptr);
    EXPECT_EQ(m_play.PlayRuntime(), nullptr);
    EXPECT_EQ(m_play.TemporaryUndo(), nullptr);
}

/// @brief Play は編集シーンを親に預け、複製した Play 用シーンと一時 Undo を持つ。
TEST_F(PlayModeControllerTests, PlayParksEditSceneAndOwnsCloneAndTemporaryUndo) {
    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    EXPECT_TRUE(AttachedScene()->IsExecutionParked());
    EXPECT_NE(m_play.PlayScene(), nullptr);
    EXPECT_NE(m_play.PlayScene(), AttachedScene());
    EXPECT_NE(m_play.PlayRuntime(), nullptr);
    EXPECT_NE(m_play.TemporaryUndo(), nullptr);
    EXPECT_EQ(m_play.ParkedEditScene(), AttachedScene());
}

/// @brief Pause は Playing と Paused を往復し、Editor 状態では何もしない。
TEST_F(PlayModeControllerTests, PauseTogglesBetweenPlayingAndPausedAndIgnoresEditorState) {
    m_play.Pause();
    EXPECT_TRUE(m_play.IsInEditor());

    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    m_play.Pause();
    EXPECT_TRUE(m_play.IsPaused());
    EXPECT_FALSE(m_play.IsPlaying());
    m_play.Pause();
    EXPECT_TRUE(m_play.IsPlaying());
}

/// @brief コマ送りの要求は Paused のときだけ受け付け、1 回だけ消費される。
TEST_F(PlayModeControllerTests, StepRequestIsAcceptedOnlyWhilePausedAndConsumedOnce) {
    m_play.RequestStep();
    EXPECT_FALSE(m_play.ConsumeStep());

    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    m_play.RequestStep();
    EXPECT_FALSE(m_play.ConsumeStep());

    m_play.Pause();
    m_play.RequestStep();
    EXPECT_TRUE(m_play.ConsumeStep());
    EXPECT_FALSE(m_play.ConsumeStep());
}

/// @brief Stop は停止を予約するだけで、状態は安全点の ApplyPendingRestore で Editor へ戻る。
TEST_F(PlayModeControllerTests, StopReservesRestoreAndApplyPendingRestoreReturnsToEditor) {
    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    m_play.Stop(*AttachedScene());
    EXPECT_TRUE(m_play.HasPendingRestore());
    EXPECT_FALSE(m_play.IsInEditor());

    ASSERT_TRUE(m_play.ApplyPendingRestore(*AttachedScene()));
    EXPECT_TRUE(m_play.IsInEditor());
    EXPECT_FALSE(m_play.HasPendingRestore());
    EXPECT_EQ(m_play.PlayScene(), nullptr);
    EXPECT_EQ(m_play.PlayRuntime(), nullptr);
    EXPECT_EQ(m_play.TemporaryUndo(), nullptr);
    EXPECT_FALSE(AttachedScene()->IsExecutionParked());
}

/// @brief Editor 状態の Stop は予約を作らず、復元も何も起こさない。
TEST_F(PlayModeControllerTests, StopInEditorStateAndApplyWithoutReservationDoNothing) {
    m_play.Stop(*AttachedScene());
    EXPECT_FALSE(m_play.HasPendingRestore());
    EXPECT_FALSE(m_play.ApplyPendingRestore(*AttachedScene()));
}

/// @brief 停止予約中は新しい Play を始められない。
TEST_F(PlayModeControllerTests, PlayIsRejectedWhileRestoreIsPending) {
    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    m_play.Stop(*AttachedScene());
    auto* before = m_play.PlayScene();
    m_play.Play(*AttachedScene());
    EXPECT_EQ(m_play.PlayScene(), before);
    EXPECT_TRUE(m_play.HasPendingRestore());
}

/// @brief Cancel は Play 中でも停止予約中でも Editor へ戻し、繰り返しても安全。
TEST_F(PlayModeControllerTests, CancelReturnsToEditorFromAnyStateAndIsIdempotent) {
    m_play.Cancel();
    EXPECT_TRUE(m_play.IsInEditor());

    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    m_play.Pause();
    m_play.Cancel();
    EXPECT_TRUE(m_play.IsInEditor());
    EXPECT_FALSE(AttachedScene()->IsExecutionParked());

    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    m_play.Stop(*AttachedScene());
    m_play.Cancel();
    EXPECT_TRUE(m_play.IsInEditor());
    EXPECT_FALSE(m_play.HasPendingRestore());
    m_play.Cancel();
    EXPECT_TRUE(m_play.IsInEditor());
}

/// @brief Editor との協調用の状態は、Bind 前でも安全な初期値を持つ。
TEST_F(PlayModeControllerTests, EditorCoordinationStateHasSafeDefaultsBeforeBind) {
    EXPECT_FALSE(m_play.IsShadowBakePending());
    EXPECT_TRUE(m_play.AllowsPhysicalInput());
    EXPECT_FALSE(m_play.IsViewportLayoutActive());
    EXPECT_TRUE(m_play.PanelVisibilityBeforeLayout().empty());
    m_play.ClearScriptQuitRequest();
}

/// @brief 実行中の ProjectRuntime は、Play 中は Play 用、それ以外は編集用を返す。
TEST_F(PlayModeControllerTests, ActiveRuntimeFollowsPlayState) {
    scene::ProjectRuntime editRuntime;
    editor::PlayModeHost host;
    host.editRuntime = &editRuntime;
    m_play.Bind(std::move(host));
    EXPECT_EQ(&m_play.ActiveRuntime(), &editRuntime);

    ASSERT_NO_FATAL_FAILURE(StartPlaying());
    EXPECT_EQ(&m_play.ActiveRuntime(), m_play.PlayRuntime());
    EXPECT_NE(&m_play.ActiveRuntime(), &editRuntime);

    m_play.Cancel();
    EXPECT_EQ(&m_play.ActiveRuntime(), &editRuntime);
}

} // namespace
} // namespace fbzz::tests
