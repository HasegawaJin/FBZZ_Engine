/// @file    ProjectSettingsAutoSave.cpp
/// @brief   ProjectSettings.toml の変化検出と自動保存。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Project/ProjectSettingsAutoSave.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Util/LocalClock.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileSystem.hpp>
#include <utility>

namespace fbzz::editor {

void ProjectSettingsAutoSave::CaptureBaseline(EditorContext& ctx)
{
    m_savedToml = ctx.projectSettings.ToToml();
    m_lastToml  = m_savedToml;
    m_failedToml.clear();
    ctx.projectSettingsSaveState = EditorContext::SettingsSaveState::Saved;
    ctx.projectSettingsSavedClock.clear();
}

bool ProjectSettingsAutoSave::SaveNow(EditorContext& ctx)
{
    if (m_path.empty()) {
        return false;
    }
    std::string toml = ctx.projectSettings.ToToml();
    if (!util::FileSystem::WriteText(m_path, toml)) {
        ctx.projectSettingsSaveState = EditorContext::SettingsSaveState::Failed;
        m_lastToml   = toml;
        m_failedToml = std::move(toml);
        FBZZ_LOG_ERROR("ProjectSettings: failed to write %s", m_path.c_str());
        return false;
    }
    m_lastToml  = toml;
    m_savedToml = std::move(toml);
    m_idleTime  = 0.0f;
    ctx.projectSettingsSaveState  = EditorContext::SettingsSaveState::Saved;
    ctx.projectSettingsSavedClock = LocalClockNow();
    return true;
}

void ProjectSettingsAutoSave::Tick(EditorContext& ctx, float dt, bool anyItemActive)
{
    if (m_path.empty()) {
        return;
    }

    if (ctx.requests.Take<request::SaveProjectSettings>()) {
        SaveNow(ctx);
        return;
    }

    m_idleTime  += dt;
    m_pollTimer += dt;
    if (m_pollTimer < POLL_INTERVAL_SEC) {
        return;
    }
    m_pollTimer = 0.0f;

    std::string toml = ctx.projectSettings.ToToml();
    if (toml == m_savedToml) {
        // Undo で保存済みの内容へ戻った場合もここで «保存済み» に戻す。
        if (ctx.projectSettingsSaveState == EditorContext::SettingsSaveState::Pending) {
            ctx.projectSettingsSaveState = EditorContext::SettingsSaveState::Saved;
        }
        m_lastToml = std::move(toml);
        return;
    }
    if (toml != m_lastToml) {
        m_lastToml = std::move(toml);
        m_idleTime = 0.0f;
    }
    // 書けなかった内容のままなら再試行しない (毎ポーリングで Console を埋めない)。次の変更か Retry を待つ。
    if (ctx.projectSettingsSaveState == EditorContext::SettingsSaveState::Failed
        && m_lastToml == m_failedToml) {
        return;
    }
    ctx.projectSettingsSaveState = EditorContext::SettingsSaveState::Pending;

    // 掴んでいる最中 (ドラッグ・文字入力) は書かない。離してから待ちを数える。
    if (anyItemActive) {
        m_idleTime = 0.0f;
        return;
    }
    if (m_idleTime < SAVE_DELAY_SEC) {
        return;
    }
    SaveNow(ctx);
}

} // namespace fbzz::editor
