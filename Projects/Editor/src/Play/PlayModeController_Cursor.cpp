/// @file    PlayModeController_Cursor.cpp
/// @brief   Play 中の OS カーソルの拘束・解放・Escape での停止を扱う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/EditorContext.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Input/Input.hpp>
#include <imgui.h>
#include <imgui_internal.h>

namespace fbzz::editor {

void PlayModeController::UpdateCursorControls()
{
    const bool playing = !IsInEditor() && !HasPendingRestore();
    if (!playing) {
        if (m_cursorApplied) {
            core::Cursor::ResetForEditor();
        }
        if (m_inputPolicyApplied) {
            // 通常の Editor のフォーカス挙動へ戻す。バッチのホストは、そのプロセスの方針を保つ。
            core::Cursor::SetPhysicalInputAllowed(m_previousPhysicalInputAllowed);
            m_inputPolicyApplied = false;
        }
        m_cursorApplied = false;
        m_cursorReleased = false;
        m_cursorAcquireAttempts = 0;
        Ctx().requests.Cancel<request::CaptureGameCursor>();
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::NOT_PLAYING);
        core::Cursor::SetSuppressed(true);
        return;
    }

    const bool firstFrame = !m_cursorApplied;
    m_cursorApplied = true;
    if (!m_allowsPhysicalInput) {
        m_cursorAcquireAttempts = 0;
        Ctx().requests.Cancel<request::CaptureGameCursor>();
        Ctx().requests.Cancel<request::FocusGameViewport>();
        core::Cursor::SetSuppressed(true);
        return;
    }
    if (firstFrame && Ctx().playFocusMode != EditorContext::PlayFocusMode::Unfocused) {
        m_cursorAcquireAttempts = 2;
    }
    if (Ctx().gameViewportRectValid) {
        core::Cursor::SetClipRegion(Ctx().gameViewportOriginX, Ctx().gameViewportOriginY,
                                   Ctx().gameViewportWidth, Ctx().gameViewportHeight);
    } else {
        core::Cursor::ClearClipRegion();
    }

    const bool captureRequested = Ctx().requests.Has<request::CaptureGameCursor>();
    Ctx().requests.Cancel<request::CaptureGameCursor>();
    const auto* imguiContext = ImGui::GetCurrentContext();
    const bool movingWindow = imguiContext && imguiContext->MovingWindow != nullptr;
    const bool paused = IsPaused();
    const bool gameFocused = Ctx().gameViewportFocused;
    const bool freeOverride = Ctx().playCursorOverride == EditorContext::PlayCursorOverride::Free;
    const bool textInput = imguiContext && ImGui::GetIO().WantTextInput;
    const bool releaseRequested = !textInput && input::Input::PhysicalKeyHeld(input::KeyCode::SHIFT)
        && input::Input::PhysicalKeyDown(input::KeyCode::F1);
    const auto cursorState = core::Cursor::GetState();
    if (releaseRequested || !cursorState.windowActive || paused || movingWindow
        || (!firstFrame && cursorState.suspendedReason == core::CursorSuspendReason::RELEASED)) {
        m_cursorAcquireAttempts = 0;
    }

    core::Cursor::SetSuppressed(freeOverride || paused || !gameFocused
                               || movingWindow || !Ctx().gameViewportRectValid);
    if (releaseRequested) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::RELEASED);
        m_cursorReleased = true;
    } else if (paused) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::PAUSED);
    } else if (!Ctx().gameViewportRectValid) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::TARGET_UNAVAILABLE);
    } else if (movingWindow) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::WINDOW_MOVING);
    } else if (!gameFocused) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::GAME_VIEW_UNFOCUSED);
    } else if (captureRequested || m_cursorAcquireAttempts > 0) {
        if (core::Cursor::AcquireGameInput()) {
            m_cursorReleased = false;
            m_cursorAcquireAttempts = 0;
        }
    }
    if (m_cursorAcquireAttempts > 0) {
        --m_cursorAcquireAttempts;
    }
    core::Cursor::ApplyLock();
    if (releaseRequested || !Ctx().activeScene || textInput
        || !input::Input::PhysicalKeyDown(input::KeyCode::ESCAPE)) {
        return;
    }

    // 既存の Escape による解放・停止の挙動を保つ。Shift+F1 は解放だけを行う。
    if (core::Cursor::IsGameInputOwned() && !core::Cursor::IsSuppressed()
        && core::Cursor::GetRequestedPolicy().CapturesCursor()) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::RELEASED);
        m_cursorReleased = true;
        return;
    }
    if (!m_cursorReleased && Ctx().playFocusMode != EditorContext::PlayFocusMode::Focused) {
        return;
    }
    StopSession();
    core::Cursor::ResetForEditor();
    m_cursorApplied = false;
    m_cursorReleased = false;
    m_cursorAcquireAttempts = 0;
}

} // namespace fbzz::editor
