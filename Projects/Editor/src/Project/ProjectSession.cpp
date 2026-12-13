/// @file    ProjectSession.cpp
/// @brief   プロジェクトを開く・閉じる・切り替える手順。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Editor/Project/ProjectSession.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/BuildPipeline/ShaderHotReloadService.hpp>
#include <Editor/Import/Settings/ImportCacheStore.hpp>
#include <Editor/Panels/Inspector/InspectorPanel.hpp>
#include <Editor/Play/StandalonePlaySession.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Editor/Profiler/ProfilerWidgets.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/Project/ProjectSettingsAutoSave.hpp>
#include <Editor/Scene/Persistence/SceneAutoSaveService.hpp>
#include <Editor/Scene/Persistence/SceneDocumentService.hpp>
#include <Editor/Scene/Persistence/SceneIO.hpp>
#include <Editor/Script/Managed/ManagedScriptEditor.hpp>
#include <Editor/Script/Managed/ManagedSdkBinding.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Application.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Profiler/ScriptProfiler.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <imgui.h>
#include <toml++/toml.hpp>
#include <Windows.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace fbzz::editor {

namespace {

/// @brief 新規プロジェクトで ImGui のレイアウトファイルが無いときに読み込む既定の配置。
constexpr const char* PROJECT_SESSION_DEFAULT_IMGUI_LAYOUT =
    "[Window][##statusbar]\n"
    "Pos=0,970\n"
    "Size=1904,32\n"
    "Collapsed=0\n"
    "\n"
    "[Window][##DockSpaceHost]\n"
    "Pos=0,0\n"
    "Size=1904,993\n"
    "Collapsed=0\n"
    "\n"
    "[Window][Debug##Default]\n"
    "Pos=60,60\n"
    "Size=400,400\n"
    "Collapsed=0\n"
    "\n"
    "[Window][Scene Hierarchy]\n"
    "Pos=0,19\n"
    "Size=209,974\n"
    "Collapsed=0\n"
    "DockId=0x00000001,0\n"
    "\n"
    "[Window][Inspector]\n"
    "Pos=1675,19\n"
    "Size=229,974\n"
    "Collapsed=0\n"
    "DockId=0x00000004,0\n"
    "\n"
    "[Window][Scene]\n"
    "Pos=211,19\n"
    "Size=1462,667\n"
    "Collapsed=0\n"
    "DockId=0x00000007,0\n"
    "\n"
    "[Window][Game]\n"
    "Pos=211,19\n"
    "Size=1462,667\n"
    "Collapsed=0\n"
    "DockId=0x00000007,2\n"
    "\n"
    "[Window][UI]\n"
    "Pos=211,19\n"
    "Size=1462,667\n"
    "Collapsed=0\n"
    "DockId=0x00000007,1\n"
    "\n"
    "[Window][Console]\n"
    "Pos=211,688\n"
    "Size=1462,305\n"
    "Collapsed=0\n"
    "DockId=0x00000005,1\n"
    "\n"
    "[Window][Asset Browser]\n"
    "Pos=211,688\n"
    "Size=1462,305\n"
    "Collapsed=0\n"
    "DockId=0x00000005,0\n"
    "\n"
    "[Window][Project Settings]\n"
    "Pos=211,19\n"
    "Size=1462,594\n"
    "Collapsed=0\n"
    "DockId=0x00000007,3\n"
    "\n"
    "[Window][New Scene]\n"
    "Pos=820,459\n"
    "Size=264,75\n"
    "Collapsed=0\n"
    "\n"
    "[Docking][Data]\n"
    "DockSpace       ID=0xFF535877 Window=0xE26AC72C Pos=0,19 Size=1904,974 Split=X\n"
    "  DockNode      ID=0x00000001 Parent=0xFF535877 SizeRef=209,1042 HiddenTabBar=1 Selected=0xB8729153\n"
    "  DockNode      ID=0x00000006 Parent=0xFF535877 SizeRef=1703,1042 Split=X\n"
    "    DockNode    ID=0x00000003 Parent=0x00000006 SizeRef=1478,1042 Split=Y\n"
    "      DockNode  ID=0x00000007 Parent=0x00000003 SizeRef=1464,683 CentralNode=1 Selected=0xD1EB2482\n"
    "      DockNode  ID=0x00000005 Parent=0x00000003 SizeRef=1464,305 Selected=0x36AF052B\n"
    "    DockNode    ID=0x00000004 Parent=0x00000006 SizeRef=229,1042 HiddenTabBar=1 Selected=0x36DC96AB\n";

std::string ResolveScenePathForProject(const std::string& projectRoot, const std::string& scenePath)
{
    if (scenePath.empty()) {
        return {};
    }
    const std::filesystem::path rootPath = util::path_util::FromUtf8(projectRoot);
    std::filesystem::path candidate = util::path_util::FromUtf8(scenePath);
    if (!candidate.is_absolute()) {
        candidate = rootPath / candidate;
    }
    return util::path_util::ToUtf8(util::path_util::MakeAbsolute(candidate));
}

bool IsScenePathInsideProject(const std::string& projectRoot, const std::string& scenePath)
{
    if (projectRoot.empty() || scenePath.empty()) {
        return false;
    }
    if (asset::ClassifyAssetPath(scenePath) != asset::AssetKind::Scene) {
        return false;
    }
    if (!util::file_io::Exists(scenePath)) {
        return false;
    }

    const std::filesystem::path rootPath = util::path_util::MakeAbsolute(util::path_util::FromUtf8(projectRoot));
    const std::filesystem::path sceneFs  = util::path_util::MakeAbsolute(util::path_util::FromUtf8(scenePath));
    return util::path_util::IsChildPathText(
        util::path_util::ToUtf8(sceneFs),
        util::path_util::ToUtf8(rootPath));
}

std::filesystem::path SelectedSdkEnvironmentRoot()
{
    const DWORD size = GetEnvironmentVariableW(L"FBZZ_SDK_ROOT", nullptr, 0);
    if (size <= 1) {
        return {};
    }
    std::wstring value(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(L"FBZZ_SDK_ROOT", value.data(), size);
    if (!written || written >= size) {
        return {};
    }
    value.resize(written);
    return std::filesystem::path(value);
}


} // namespace

ProjectSession::ProjectSession() = default;
ProjectSession::~ProjectSession() = default;

void ProjectSession::Bind(ProjectSessionHooks hooks)
{
    m_hooks = std::move(hooks);
}

void ProjectSession::LoadBuildMetadata(EditorContext& ctx, const std::filesystem::path& engineRoot)
{
    ctx.engineRoot = util::path_util::ToUtf8(engineRoot);
    ctx.projectBuildRoot.clear();
    ctx.standaloneTargetName = "SandboxStandalone";
    if (ctx.projectRoot.empty()) {
        return;
    }

    std::string projectText;
    if (!util::file_io::ReadText(ctx.projectRoot + "/.fbzz_proj", projectText)) {
        return;
    }

    toml::parse_result result = toml::parse(projectText);
    if (!result) {
        return;
    }

    const toml::table& table = result.table();
    const std::string buildRoot = table["project"]["build_root"].value_or(std::string{});
    if (!buildRoot.empty() && buildRoot.rfind("{{", 0) != 0) {
        std::filesystem::path path = util::path_util::FromUtf8(buildRoot);
        if (!path.is_absolute()) {
            path = util::path_util::FromUtf8(ctx.projectRoot) / path;
        }
        ctx.projectBuildRoot = util::path_util::ToUtf8(path.lexically_normal());
    }

    const std::string standaloneTarget = table["project"]["standalone_target_name"].value_or(std::string{});
    if (!standaloneTarget.empty() && standaloneTarget.rfind("{{", 0) != 0) {
        ctx.standaloneTargetName = standaloneTarget;
    }

    const std::string targetName = table["project"]["target_name"].value_or(std::string{});
    if (!targetName.empty() && targetName.rfind("{{", 0) != 0) {
        if (standaloneTarget.empty()) {
            ctx.standaloneTargetName = targetName + "Standalone";
        }
        ctx.projectTargetName    = targetName;
    }
}

bool ProjectSession::Open(const std::string& projectRoot, const std::string& projectSettingsPath, const std::string& scenePath)
{
    EditorContext& ctx = *m_hooks.ctx;
    EditorSettings& settings = *m_hooks.settings;

    if (m_hooks.sceneDocument->RejectWhileSceneSaving()) {
        return false;
    }
    if (ctx.modelImportBusy && ctx.modelImportBusy()) {
        FBZZ_LOG_WARN("Project switch waits for model imports to finish.");
        return false;
    }
    m_hooks.standalonePlay->Shutdown();
    scene::ScriptProfiler::AdvanceRuntimeEpoch();
    scene::ScriptProfiler::SetExecutionMode(false);
    if (ctx.profilerHistory) {
        ctx.profilerHistory->Reset();
    }
    if (ctx.profilerView) {
        ResetProfilerWidgets(*ctx.profilerView);
    }
    if (!ctx.activeScene || !ctx.resources) {
        return false;
    }
    ManagedSdkBinding sdkBinding;
    std::string sdkDiagnostic;
    if (!ResolveProjectManagedSdkBinding(ManagedEditorExecutable(), util::path_util::FromUtf8(projectRoot),
        SelectedSdkEnvironmentRoot(), FBZZ_CMAKE_CONFIG, sdkBinding, sdkDiagnostic)) {
        FBZZ_LOG_ERROR("Editor SDK selection rejected: %s", sdkDiagnostic.c_str());
        return false;
    }
    m_hooks.packageBuild->Cancel();
    m_hooks.packageBuild->Reset();
    // 前プロジェクトの編集 document と保存 callback を、管理 runtime と context の切替より先に破棄する。
    InspectorPanel::ResetPendingDataAssetSaves();
    Close();

    ctx.projectRoot  = projectRoot;
    ctx.gameViewportLayout = EditorContext::GameViewportLayout::AUTOMATIC;
    ctx.editorSceneState.Clear();

    // EditorConfig を Assets/EditorConfig/ からロード
    // Init() では projectRoot が未確定なのでここで読む。lastScenePath を Open 内で
    // 参照するため、他の初期化より前に済ませる。
    {
        const std::string configDir = projectRoot + "/Assets/EditorConfig";
        util::dir_util::EnsureDirectory(configDir);
        settings.Load(configDir + "/editor_settings.toml", projectRoot);
        ctx.inspectorSectionState = settings.panelState.inspectorSections;

        // EditorSettings → EditorContext への全フィールド適用。EditorSettings は TOML の
        // raw 値、EditorContext はライブ値を保持し、Open で一括コピー、Shutdown で
        // 逆方向に書き戻す。
        m_hooks.applyEditorSettings();

        // ImGui レイアウトファイルも同ディレクトリに配置する。io.IniFilename は const
        // char* を保持するため、メンバ文字列のアドレスを渡して寿命を保証する。
        m_imguiIniPath = configDir + "/imgui_layout.ini";
        ImGui::GetIO().IniFilename = m_imguiIniPath.c_str();
        if (!util::file_io::Exists(m_imguiIniPath)) {
            // LoadIniSettingsFromMemory は SettingsLoaded フラグを立てるため、
            // その後の NewFrame() でファイルから上書きされることはない。
            ImGui::LoadIniSettingsFromMemory(PROJECT_SESSION_DEFAULT_IMGUI_LAYOUT);
        }

        SceneIO::SetProjectRoot(projectRoot);
    }

    // 参照を失った import 生成物を片付ける。ルートを配ると Asset Browser が未 import の
    // 走査を始めるため、それより前に孤児を落としておかないと数え直しになる。
    if (settings.general.sweepOrphanedBakedOnOpen) {
        const auto sweep = asset::AssetDatabase::SweepOrphanedBaked(false);
        if (sweep.aborted) {
            FBZZ_LOG_WARN("ProjectSession: baked sweep skipped (%s)", sweep.abortReason.c_str());
        } else if (sweep.removed > 0) {
            // 生成物と fingerprint はキーが同じ guid。片方だけ残すと «記録はあるのに
            // 焼き上がりが無い» 状態になり、再インポートの判定が狂う。
            ImportCacheStore::Forget(sweep.removedGuids);
            Toast::Info("Cleaned " + std::to_string(sweep.removed)
                        + " unused import cache folders ("
                        + std::to_string(sweep.bytesFreed / (1024 * 1024)) + " MB)");
        }
    }

    LoadBuildMetadata(ctx, sdkBinding.root);
    // ルートは開いている枚数ぶん全部に配る。1 枚目だけだと 2 枚目以降が前のプロジェクトの
    // Assets を指したままになり、消えたパスを一覧しようとする。
    if (!ctx.projectRoot.empty()) {
        m_hooks.setAssetBrowserRoots(asset::ProjectAssetsDirText(ctx.projectRoot));
    }

    // パネル固有の設定を適用する。Asset Browser は前回のフォルダをルート配下かどうかで
    // 検証するため、ルートを配った後でないと必ず捨てられる。
    m_hooks.loadPanelSettings();

    if (!projectSettingsPath.empty()) {
        m_hooks.projectSettings->SetPath(projectSettingsPath);
        ctx.projectSettings.Load(projectSettingsPath);
        ctx.projectSettingsPath = projectSettingsPath;
        Time::targetFps = ctx.projectSettings.app.targetFps;
        if (auto* audioManager = core::Application::Get().GetAudioManager()) {
            audioManager->SetVoiceLimit(
                static_cast<size_t>(ctx.projectSettings.audio.voiceLimit));
            audioManager->ApplyBusLayout(ctx.projectSettings.audio.BuildBusLayout());
        }
    }

    // Debug メニューのレンダリング設定はエディター個人設定であり projectSettings より
    // 優先する。projectSettings.Load() の後に上書きし、プロジェクト共有値に左右されない。
    ctx.projectSettings.debugView.showColliders        = settings.debugOverlay.showColliders;
    ctx.projectSettings.debugView.showUIRects          = settings.debugOverlay.showUIRects;
    ctx.projectSettings.debugView.showTerrainCollision = settings.debugOverlay.showTerrainCollision;
    ctx.projectSettings.debugView.showDecalBounds      = settings.debugOverlay.showDecalBounds;
    ctx.projectSettings.debugView.showNavMesh          = settings.debugOverlay.showNavMesh;
    ctx.projectSettings.debugView.showNavSensors       = settings.debugOverlay.showNavSensors;
    ctx.projectSettings.debugView.navMeshDrawMode =
        static_cast<scene::NavMeshDrawMode>(std::clamp(settings.debugOverlay.navMeshDrawMode, 0, 4));
    ctx.projectSettings.debugView.navMeshDrawDistance  = settings.debugOverlay.navMeshDrawDistance;
    ctx.projectSettings.render.plan.viewMode = static_cast<renderer::ViewMode>(settings.debugOverlay.viewMode);

    // 上書きの後で «保存済み» を採る。ファイルの本文ではなく今の値を基準にしないと、
    // 開いただけで (表記揺れ・個人設定の上書きで) 未保存扱いになり即座に書き直す。
    m_hooks.projectSettings->CaptureBaseline(ctx);

    ctx.scriptsSourceDir = util::path_util::ToUtf8(
        asset::ProjectAssetsDirPath(util::path_util::FromUtf8(projectRoot)) / L"Scripts");
    m_hooks.shaderHotReload->OnProjectOpened(ctx);
    if (auto& app = core::Application::Get(); app.GetWindowWidth() != 0) {
        app.GetWindow().Startup().Report(L"Starting C# runtime", 0.57f);
    }
    m_managedScripts = std::make_unique<ManagedScriptEditor>();
    m_managedScripts->Init(util::path_util::FromUtf8(projectRoot),
        util::path_util::FromUtf8(ctx.engineRoot));
    ctx.managedScripts = m_managedScripts.get();
    ctx.managedBuildBusy = m_managedScripts->IsBusy();

    // PrefabSerializer は Editor 側にあり Engine から直接呼べないので、実装を注入する。
    // PrefabRef::path は "Assets/..." 起点の相対パスなので絶対パスへ直してから渡す。
    const std::string capturedRoot = projectRoot;
    scene::Script::SetPrefabInstantiationCallback([capturedRoot](scene::Scene& s, const std::string& path,
                                                   std::vector<scene::EntityID>& roots) {
        const std::string diskPath = ToProjectAssetDiskPath(capturedRoot, path);
        return PrefabSerializer::Instantiate(s, diskPath, roots);
    });

    const std::string sceneToOpen = ChooseInitialScene(projectRoot, scenePath, settings.sceneFile.lastPath,
                                                       ctx.projectSettings.game.runtime.startScene);
    if (!sceneToOpen.empty() && !m_hooks.sceneDocument->LoadInitialScene(sceneToOpen)) {
        return false;
    }

    // 印を書く前に前回の印を見る。書いた後だと毎回 «異常終了» に見える。
    m_hooks.sceneAutoSave->DetectCrashRecovery(ctx);
    m_hooks.sceneAutoSave->WriteSessionLock(ctx);

    FBZZ_LOG_INFO("Opened project: %s", ctx.projectRoot.c_str());
    m_hooks.sceneDocument->UpdateWindowTitle();

    if (ctx.aiCommandBusEnabled) {
        // プロジェクト自体は開けるため失敗を致命扱いにせず、AI Settings から再試行可能にする。
        if (!ctx.startAiCommandBus || !ctx.startAiCommandBus()) {
            FBZZ_LOG_ERROR("Failed to start the AI Command Bus from the saved settings");
        }
    } else if (ctx.stopAiCommandBus) {
        // プロジェクト切替で自動開始設定が無効になった場合は、前プロジェクトの待受を残さない。
        ctx.stopAiCommandBus();
    }

    return true;
}

void ProjectSession::Close()
{
    EditorContext& ctx = *m_hooks.ctx;
    if (m_managedScripts) {
        m_managedScripts->Shutdown(ctx.activeScene);
    }
    m_managedScripts.reset();
    ctx.managedScripts = nullptr;
    ctx.managedBuildBusy = false;
}

std::string ProjectSession::ChooseInitialScene(const std::string& projectRoot, const std::string& requestedScene,
                                               const std::string& lastScene, const std::string& startScene)
{
    std::string sceneToOpen = requestedScene;
    const std::string lastScenePath = ResolveScenePathForProject(projectRoot, lastScene);
    if (IsScenePathInsideProject(projectRoot, lastScenePath)) {
        sceneToOpen = lastScenePath;
    } else if (sceneToOpen.empty() && !startScene.empty()) {
        sceneToOpen = ResolveScenePathForProject(projectRoot, startScene);
    }
    return sceneToOpen;
}

} // namespace fbzz::editor
