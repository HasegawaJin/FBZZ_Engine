/// @file    ShaderHotReloadService.cpp
/// @brief   HLSL ソースの変更検知、差分コンパイル、シェーダー再読み込みの進行。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Editor/BuildPipeline/ShaderHotReloadService.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/ShaderCompileDiagnostics.hpp>
#include <imgui.h>
#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <system_error>
#include <vector>

namespace fbzz::editor {

namespace {

constexpr float HOT_RELOAD_TREE_POLL_INTERVAL = 0.5f; ///< ソースツリーの指紋を取り直す間隔 [s]。

/// @brief HLSL ツリー指紋へ 64bit 値を FNV-1a で混ぜる。
/// @note 更新時刻の最大値だけでは、ファイル削除や時刻を維持した改名を検知できない。
void MixShaderFingerprint(std::uint64_t& fingerprint, std::uint64_t value)
{
    for (int byteIndex = 0; byteIndex < 8; ++byteIndex) {
        fingerprint ^= static_cast<std::uint8_t>(value >> (byteIndex * 8));
        fingerprint *= ::fbzz::util::FNV1A_64_PRIME;
    }
}

}

/// @brief HLSL/HLSLI と統合スクリプトのパス・更新時刻・サイズから決定的なツリー指紋を作る。
/// @note 追加・更新・削除・改名のすべてを 1 つの比較で検知し、CSO/meta は監視対象から除外する。
std::uint64_t ShaderHotReloadService::ComputeSourceFingerprint(const std::filesystem::path& root)
{
    std::vector<std::filesystem::path> sourcePaths;
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(
        root, std::filesystem::directory_options::skip_permission_denied, error);
    const std::filesystem::recursive_directory_iterator end;
    while (iterator != end) {
        if (error) {
            error.clear();
            iterator.increment(error);
            continue;
        }

        const std::filesystem::path path = iterator->path();
        if (iterator->is_directory(error)) {
            const std::wstring directoryName = path.filename().wstring();
            if (directoryName == L"compiled" || directoryName == L"compiled_dx12") {
                iterator.disable_recursion_pending();
            }
            iterator.increment(error);
            continue;
        }

        const std::wstring extension = path.extension().wstring();
        if (extension == L".hlsl" || extension == L".hlsli"
            || path.filename() == L"compile_shaders.ps1") {
            sourcePaths.push_back(path);
        }
        iterator.increment(error);
    }
    if (sourcePaths.empty()) {
        return 0;
    }

    std::sort(sourcePaths.begin(), sourcePaths.end());
    std::uint64_t fingerprint = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
    MixShaderFingerprint(fingerprint, sourcePaths.size());
    for (const std::filesystem::path& path : sourcePaths) {
        const std::wstring relativePath = path.lexically_relative(root).generic_wstring();
        for (const wchar_t codeUnit : relativePath) {
            MixShaderFingerprint(fingerprint, static_cast<std::uint16_t>(codeUnit));
        }

        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
            continue;
        }
        MixShaderFingerprint(fingerprint, info.ftLastWriteTime.dwHighDateTime);
        MixShaderFingerprint(fingerprint, info.ftLastWriteTime.dwLowDateTime);
        MixShaderFingerprint(fingerprint, info.nFileSizeHigh);
        MixShaderFingerprint(fingerprint, info.nFileSizeLow);
    }
    return fingerprint;
}

/// @brief HLSL の再コンパイル結果を renderer の実際の読込先へ反映する。
/// @note EditorLauncher / sandbox は起動時にカレントディレクトリを exe 隣へ変更し、Renderer は バックエンド別 compiled ディレクトリを相対パスで開くため、ここにも同期が要る。
bool ShaderHotReloadService::SyncCompiledToRuntimeAssets(const std::filesystem::path& hlslSourceDir)
{
    if (hlslSourceDir.empty()) {
        return false;
    }

    const std::filesystem::path shaderDestination =
        util::dir_util::GetCurrentDirectory() / L"Assets" / L"shaders";
    if (shaderDestination.empty()) {
        return false;
    }
    bool copiedAny = false;
    for (const std::filesystem::path directory : {L"compiled", L"compiled_dx12"}) {
        const std::filesystem::path src = hlslSourceDir / directory;
        const std::filesystem::path dst = shaderDestination / directory;
        if (!util::file_io::Exists(src)) {
            continue;
        }
        if (!util::path_util::SamePath(src, dst)
            && !util::dir_util::CopyDirectoryRecursive(src, dst)) {
            return false;
        }
        copiedAny = true;
    }
    return copiedAny;
}

void ShaderHotReloadService::OnProjectOpened(EditorContext& ctx)
{
    if (m_compiler.GetState() == Compiler::State::Building) {
        m_compiler.Cancel();
        ctx.buildConsole->EndBuildCancelled();
    }
    m_compiler.Reset();
    // 旧プロジェクトの結果を捨てる。TaskSystem のジョブは this を保持せず、破棄時にも待機しない。
    m_sourceScan         = {};
    m_sourceFingerprint  = 0;
    m_compilePending     = false;
    m_debounceTimer      = 0.0f;
    m_dirtyPollTimer     = 0.0f;
    m_sourceDir.clear();
    m_compileScript.clear();
    ctx.hlslSourceDir = asset::AssetManager::ResolveAssetPath("Assets/Shaders");
    if (ctx.projectRoot.empty()) {
        return;
    }

    // 未作成の Shaders も監視する。書き込み先がリンクでプロジェクト外へ転送される場合は受け付けない。
    std::error_code error;
    const auto projectRoot = std::filesystem::weakly_canonical(
        util::path_util::FromUtf8(ctx.projectRoot), error);
    if (error) {
        return;
    }
    const auto shaderDir = asset::ProjectAssetsDirPath(projectRoot) / L"Shaders";
    const auto realShaderDir = std::filesystem::weakly_canonical(shaderDir, error);
    if (error || !util::path_util::IsChildPathText(util::path_util::ToUtf8(realShaderDir),
                                                  util::path_util::ToUtf8(projectRoot))) {
        FBZZ_LOG_WARN("HLSL: cannot monitor project shader directory: %s",
                      util::path_util::ToUtf8(shaderDir).c_str());
        return;
    }

    auto script = shaderDir / L"compile_shaders.ps1";
    if (!util::file_io::Exists(script)) {
        const auto engineRoot = util::path_util::FromUtf8(ctx.engineRoot);
        script = engineRoot / L"share/fbzz/Assets/Shaders/compile_shaders.ps1";
        if (!util::file_io::Exists(script)) {
            script = engineRoot / L"Assets/Shaders/compile_shaders.ps1";
        }
        if (!util::file_io::Exists(script)) {
            FBZZ_LOG_WARN("HLSL: compiler script missing in SDK or source tree: %s", ctx.engineRoot.c_str());
            return;
        }
    }
    m_sourceDir = shaderDir;
    m_compileScript = std::move(script);
    if (!ctx.hotReloadEnabled) {
        return;
    }

    // 起動していない間に削除されたソースの CSO も差分スクリプトで掃除する。
    m_sourceFingerprint = ComputeSourceFingerprint(m_sourceDir);
    m_compilePending = m_sourceFingerprint != 0
        || util::file_io::Exists(m_sourceDir / L"compiled_dx12");
    FBZZ_LOG_INFO("HLSL: hot reload is on for %s", util::path_util::ToUtf8(m_sourceDir).c_str());
}

void ShaderHotReloadService::PollSources(EditorContext& ctx)
{
    if (ctx.packageBuild && ctx.packageBuild->IsRunning()) {
        return;
    }
    if (!ctx.hotReloadEnabled) {
        return;
    }
    if (m_sourceDir.empty()) {
        return;
    }
    if (ctx.playMode && !ctx.playMode->IsInEditor()) {
        return;
    }
    if (m_compiler.GetState() == Compiler::State::Building) {
        return;
    }
    if (m_compilePending) {
        return;
    }

    FBZZ_PROFILE_SCOPE("HotReload::PollHlsl");
    if (!m_sourceScan.valid()) {
        m_dirtyPollTimer += ImGui::GetIO().DeltaTime;
        if (m_dirtyPollTimer < HOT_RELOAD_TREE_POLL_INTERVAL) {
            return;
        }
        m_dirtyPollTimer = 0.0f;
        // 間隔を空けても同期 I/O のスパイクは残るため、FBX 走査と同じ共有プールへ送る。
        /// @see Docs/design/shader-reload-lifetime.md
        m_sourceScan = TaskSystem::Submit([root = m_sourceDir]() {
            return ComputeSourceFingerprint(root);
        });
        return;
    }
    // フレーム内では完了済みの結果だけを受け取り、走査の完了を待たない。
    if (m_sourceScan.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    const std::uint64_t fingerprint = m_sourceScan.get();
    if (fingerprint == m_sourceFingerprint) {
        return;
    }

    m_sourceFingerprint = fingerprint;
    m_compilePending = true;
    m_debounceTimer  = 0.5f;
    FBZZ_LOG_DEBUG("HLSL: change detected in %s; recompiling after 500 ms debounce",
                   util::path_util::ToUtf8(m_sourceDir).c_str());
}

void ShaderHotReloadService::TickCompile(EditorContext& ctx)
{
    if (m_sourceDir.empty()) {
        return;
    }
    FBZZ_PROFILE_SCOPE("HotReload::HlslCompile");

    if (m_compilePending) {
        if (ctx.packageBuild && ctx.packageBuild->IsRunning()) {
            return;
        }
        if (!ctx.hotReloadEnabled || (ctx.playMode && !ctx.playMode->IsInEditor())) {
            return;
        }
        m_debounceTimer -= ImGui::GetIO().DeltaTime;
        if (m_debounceTimer > 0.0f) {
            return;
        }

        m_compilePending = false;

        // ホットリロードは未 Configure のゲームプロジェクトでも動く必要があるため、 正式ビルド用 CMake ターゲットを経由せず、差分対応 PowerShell を直接非同期実行する。
        if (!util::file_io::Exists(m_compileScript)) {
            SetHotReloadState(ctx, EditorContext::HotReloadState::Failed, "HLSL: compile_shaders.ps1 not found");
            return;
        }

        wchar_t systemRoot[MAX_PATH]{};
        const DWORD systemRootLength = GetEnvironmentVariableW(L"SystemRoot", systemRoot, MAX_PATH);
        const std::filesystem::path powerShellPath =
            systemRootLength > 0 && systemRootLength < MAX_PATH
                ? std::filesystem::path(systemRoot) / L"System32" / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe"
                : std::filesystem::path(L"powershell.exe");

        Compiler::Config config;
        config.commandLine = L"\"" + powerShellPath.wstring()
            + L"\" -NoProfile -ExecutionPolicy Bypass -File \""
            + m_compileScript.wstring() + L"\"";
        if (m_compileScript.parent_path() == m_sourceDir) {
            config.workingDirectory = m_sourceDir;
        } else {
            config.commandLine += L" -ShaderRoot \"" + m_sourceDir.wstring() + L"\"";
            config.workingDirectory = m_sourceDir.parent_path();
        }

        renderer::ClearShaderCompileDiagnostics();
        if (!m_compiler.Start(config)) {
            renderer::ReportShaderCompileDiagnostic(
                "HLSL batch", {}, {}, "Failed to launch compile_shaders.ps1.", true);
            SetHotReloadState(ctx, EditorContext::HotReloadState::Failed, "HLSL: failed to start compile");
            return;
        }
        ctx.buildConsole->BeginBuild(BuildRecord::Kind::Hlsl);
        SetHotReloadState(ctx, EditorContext::HotReloadState::Compiling, "HLSL: compiling shaders...");
        ctx.hotReloadProgress = -1.0f;
    }

    if (m_compiler.GetState() == Compiler::State::Building) {
        m_compiler.Tick();
        ctx.buildConsole->IngestFullLog(m_compiler.GetLog());
        return;
    }

    if (m_compiler.GetState() == Compiler::State::Done) {
        ctx.buildConsole->IngestFullLog(m_compiler.GetLog());
        ctx.buildConsole->EndBuild(true, 0);
        if (m_compileScript.parent_path() == m_sourceDir
            && !SyncCompiledToRuntimeAssets(m_sourceDir)) {
            FBZZ_LOG_WARN("HLSL: runtime CSO sync failed; renderer may still use stale shader binaries");
        }
        if (auto* resources = ctx.resources;
            resources && !resources->Shaders().ReloadAll()) {
            SetHotReloadState(ctx, EditorContext::HotReloadState::Failed,
                              "HLSL: reload failed; previous shaders retained");
            ctx.hotReloadDoneTimer = 8.0f;
            m_compiler.Reset();
            return;
        }
        SetHotReloadState(ctx, EditorContext::HotReloadState::Done, "HLSL: shader reload complete");
        ctx.hotReloadDoneTimer = 3.0f;
        m_compiler.Reset();
        return;
    }

    if (m_compiler.GetState() == Compiler::State::Failed) {
        ctx.buildConsole->IngestFullLog(m_compiler.GetLog());
        ctx.buildConsole->EndBuild(false, m_compiler.GetExitCode());
        renderer::ReportShaderCompileDiagnostic(
            "HLSL batch", {}, {}, m_compiler.GetLog(), true);
        SetHotReloadState(ctx, EditorContext::HotReloadState::Failed,
                          "HLSL: compile error (exit=" +
                          std::to_string(m_compiler.GetExitCode()) + ")");
        ctx.hotReloadDoneTimer = 8.0f;
        m_compiler.Reset();
    }
}

void ShaderHotReloadService::SetHotReloadState(EditorContext& ctx, EditorContext::HotReloadState state, const std::string& msg)
{
    using State = EditorContext::HotReloadState;
    const State prev = ctx.hotReloadState;
    const bool  wasBusy = prev == State::Compiling || prev == State::Reloading;
    const double now = ImGui::GetTime();

    ctx.hotReloadState   = state;
    ctx.hotReloadMessage = msg;
    // 対象は呼び出し元の文言の接頭辞で決まる (HLSL 側はすべて "HLSL:" で始める)。
    if (!msg.empty()) {
        FBZZ_LOG_INFO("[HotReload] %s", msg.c_str());
    }

    if (state == State::Compiling && !wasBusy) {
        ctx.hotReloadStartTime  = now;
        ctx.hotReloadDoneTimer  = 0.0f;
    }
    if (state != State::Done && state != State::Failed) {
        return;
    }

    ctx.hotReloadFinishTime = now;
    // システムサウンドを使う。非同期で鳴り、エディターが最背面でも届き、音量は OS のミキサーに従う。
    if (ctx.hotReloadSound) {
        MessageBeep(state == State::Done ? MB_ICONASTERISK : MB_ICONHAND);
    }
    char text[256];
    if (state == State::Done) {
        std::snprintf(text, sizeof(text), "%s reloaded (%.1fs)",
                      "Shaders",
                      wasBusy ? now - ctx.hotReloadStartTime : 0.0);
        Toast::Push(Toast::Level::Success, text, 2.0f);
    } else {
        Toast::Error(msg.empty() ? std::string("Hot reload failed") : msg);
    }
}

} // namespace fbzz::editor
