/// @file    SceneAutoSaveService.cpp
/// @brief   編集シーンの定期退避、セッションの生存印、クラッシュ復旧の提案。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Scene/Persistence/SceneAutoSaveService.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/ModalDialog.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <utility>

namespace fbzz::editor {

std::string SceneAutoSaveService::Directory(const std::string& projectRoot)
{
    if (projectRoot.empty()) {
        return {};
    }
    return projectRoot + "/Library/AutoSave";
}

std::string SceneAutoSaveService::ScenePath(const std::string& projectRoot, const std::string& currentScenePath)
{
    const std::string dir = Directory(projectRoot);
    if (dir.empty()) {
        return {};
    }
    // 現在シーン名を基にした固定パス。無題シーンは "Untitled" を使う。 path::string() は非 ASCII で例外を投げうるため、UTF-8 変換ユーティリティを使う。
    const std::string base = currentScenePath.empty()
        ? std::string("Untitled")
        : util::path_util::ToUtf8(
              util::path_util::FromUtf8(currentScenePath).stem());
    return dir + "/" + base + ".autosave.scene";
}

std::string SceneAutoSaveService::SessionLockPath(const std::string& projectRoot)
{
    const std::string dir = Directory(projectRoot);
    if (dir.empty()) {
        return {};
    }
    return dir + "/.session_active";
}

void SceneAutoSaveService::WriteSessionLock(const EditorContext& ctx)
{
    const std::string dir = Directory(ctx.projectRoot);
    if (dir.empty()) {
        return;
    }
    util::dir_util::EnsureDirectory(dir);
    // 生存しているセッションの印。クリーンシャットダウンで消す。残っていればクラッシュとみなす。
    util::file_io::WriteText(SessionLockPath(ctx.projectRoot), ctx.currentScenePath);
}

void SceneAutoSaveService::ClearSessionLock(const EditorContext& ctx)
{
    const std::string lock = SessionLockPath(ctx.projectRoot);
    if (!lock.empty() && util::file_io::Exists(lock)) {
        util::dir_util::RemoveAll(util::path_util::FromUtf8(lock));
    }
    // 正常終了時は中間ファイルを全部消す。途中で開き直したシーンの分も残すと次回誤検知する。
    const std::string dir = Directory(ctx.projectRoot);
    if (dir.empty() || !util::file_io::Exists(dir)) {
        return;
    }
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(util::path_util::FromUtf8(dir), ec)) {
        const std::string name = util::path_util::ToUtf8(entry.path().filename());
        if (name.ends_with(".autosave.scene")) {
            util::dir_util::RemoveAll(entry.path());
        }
    }
}

void SceneAutoSaveService::DetectCrashRecovery(const EditorContext& ctx)
{
    m_crashRecoveryChecked = false;
    m_pendingRecovery.clear();

    const std::string lock     = SessionLockPath(ctx.projectRoot);
    const std::string autosave = ScenePath(ctx.projectRoot, ctx.currentScenePath);
    if (lock.empty() || autosave.empty()) {
        return;
    }
    if (!util::file_io::Exists(lock) || !util::file_io::Exists(autosave)) {
        return;
    }

    // 本体を後から保存していれば、オートセーブの方が古い。古いものを «復旧» として出さない。
    if (!ctx.currentScenePath.empty() && util::file_io::Exists(ctx.currentScenePath)) {
        const auto sceneTime    = util::file_io::LastWriteTime(util::path_util::FromUtf8(ctx.currentScenePath));
        const auto autosaveTime = util::file_io::LastWriteTime(util::path_util::FromUtf8(autosave));
        if (autosaveTime <= sceneTime) {
            return;
        }
    }
    m_pendingRecovery = autosave;
    FBZZ_LOG_WARN("CrashRecovery: previous session did not exit cleanly; found %s", autosave.c_str());
}

void SceneAutoSaveService::Tick(EditorContext& ctx, float dt, bool userInteracting)
{
    if (m_hooks.isSceneSaving && m_hooks.isSceneSaving()) {
        return;
    }
    const auto stopCounting = [this, &ctx](bool resetTimer) {
        if (resetTimer) {
            m_timer = 0.0f;
        }
        m_waitingForIdle = false;
        ctx.sceneAutoSaveRemainingSec = -1.0f;
    };

    // 変更が無ければ数え直す。Unreal と同じく «前回保存してからの経過» で測る。
    if (!ctx.sceneAutoSaveEnabled || !ctx.editScene || ctx.InPrefabEditMode() || !ctx.sceneDirty) {
        stopCounting(true);
        return;
    }
    // Play 中は編集シーンを触らない。タイマーは戻さず止めるだけで、Stop 後に続きから数える。
    if (ctx.playMode && !ctx.playMode->IsInEditor()) {
        stopCounting(false);
        return;
    }

    m_timer += dt;
    const float interval = static_cast<float>((std::max)(MIN_INTERVAL_SEC, ctx.sceneAutoSaveIntervalSec));
    const float remaining = interval - m_timer;
    ctx.sceneAutoSaveRemainingSec = (std::max)(remaining, 0.0f);
    if (remaining > 0.0f) {
        return;
    }

    // ドラッグや文字入力の最中に保存で引っかかると操作が飛ぶ。手を離すまで待つ。
    m_waitingForIdle = userInteracting;
    if (userInteracting) {
        return;
    }

    SaveNow(ctx);
}

bool SceneAutoSaveService::SaveNow(EditorContext& ctx)
{
    if (m_hooks.isSceneSaving && m_hooks.isSceneSaving()) {
        return false;
    }
    m_timer = 0.0f;
    m_waitingForIdle = false;
    if (!ctx.editScene) {
        return false;
    }

    const std::string path = ScenePath(ctx.projectRoot, ctx.currentScenePath);
    if (path.empty()) {
        return false;
    }
    return m_hooks.startBackgroundSave && m_hooks.startBackgroundSave(path);
}

void SceneAutoSaveService::DrawNotice(EditorContext& ctx)
{
    const float remaining = ctx.sceneAutoSaveRemainingSec;
    if (remaining < 0.0f || (remaining > WARNING_SEC && !m_waitingForIdle)) {
        return;
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // 右下はトーストが積まれるので、重ならない下辺中央に置く。
    const ImVec2 anchor{ viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                         viewport->WorkPos.y + viewport->WorkSize.y - ImGui::GetFrameHeight() * 2.5f };
    ImGui::SetNextWindowPos(anchor, ImGuiCond_Always, { 0.5f, 1.0f });
    ImGui::SetNextWindowBgAlpha(0.95f);
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav
        | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 12.0f, 8.0f });
    if (ImGui::Begin("##AutoSaveNotice", nullptr, kFlags)) {
        ImGui::AlignTextToFramePadding();
        if (m_waitingForIdle) {
            ImGui::TextUnformatted(LOCT("Auto-save will run when you finish the current edit..."));
        } else {
            ImGui::Text(LOCT("Auto-saving the scene in %d s"), static_cast<int>(std::ceil(remaining)));
        }

        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("Save Now"))) {
            SaveNow(ctx);
        }
        ImGui::SameLine();
        // 延期は間隔をまるごとやり直す (Unreal の Cancel と同じ)。
        if (ImGui::SmallButton(LOC("Postpone"))) {
            m_timer = 0.0f;
            m_waitingForIdle = false;
        }

        const float fraction = m_waitingForIdle ? 1.0f : 1.0f - remaining / WARNING_SEC;
        ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), { -FLT_MIN, 3.0f }, "");
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void SceneAutoSaveService::ProcessCrashRecovery()
{
    if (m_crashRecoveryChecked) {
        return;
    }
    m_crashRecoveryChecked = true;
    if (m_pendingRecovery.empty()) {
        return;
    }

    const std::string autosavePath = m_pendingRecovery;
    m_pendingRecovery.clear();

    ModalDialog::OpenConfirm(
        "Recover Unsaved Work",
        "The previous session did not exit cleanly.\n"
        "An auto-saved version of the scene was found.\n\n"
        "Restore it? (Choosing No keeps the last saved scene.)",
        [this, autosavePath]() {
            if (m_hooks.restoreScene) {
                m_hooks.restoreScene(autosavePath);
            }
        });
}

} // namespace fbzz::editor
