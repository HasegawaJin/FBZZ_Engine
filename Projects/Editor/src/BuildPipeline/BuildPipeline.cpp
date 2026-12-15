/// @file    BuildPipeline.cpp
/// @brief   Start() でビルドを開始し、Tick() を毎フレーム呼んで進める。
/// @author  Hasegawa Jin
/// @date    2026-05-31

/// @note 各ステップの詳細は BuildPipeline.hpp のコメントを参照。
#include <Editor/BuildPipeline/BuildPipeline.hpp>
#include <Editor/BuildPipeline/PackagePaths.hpp>
#include <Editor/BuildPipeline/PackageReport.hpp>
#include <Editor/BuildPipeline/ToolchainLocator.hpp>
#include "Script/Managed/ManagedScriptMetadata.hpp"
#include <Engine/Scene/Managed/Runtime/ManagedGamePackage.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Editor/Project/AppIconWriter.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Graphics/RHI/Platform/RuntimePackageValidation.hpp>
#include <toml++/toml.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor {

namespace {

std::filesystem::path FindManagedBuildEntry(std::filesystem::path root)
{
    for (int depth = 0; depth < 8 && !root.empty(); ++depth) {
        std::error_code error;
        const auto entry = root / L"Tools" / L"AgentBuild.ps1";
        if (std::filesystem::is_regular_file(entry, error) && !error) {
            return entry;
        }
        const auto parent = root.parent_path();
        if (parent == root) {
            break;
        }
        root = parent;
    }
    return {};
}

/// @brief 今日の日付を YYYY-MM-DD 形式で返す。
/// @return 日付の文字列。
/// @note 今日の日付を YYYY-MM-DD 形式で返す
std::string TodayString()
{
    const auto now      = std::chrono::system_clock::now();
    const auto time     = std::chrono::system_clock::to_time_t(now);
    tm tm_val{};
    localtime_s(&tm_val, &time);
    char buf[16]{};
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
             tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday);
    return buf;
}

std::string LowerUtf8(const std::filesystem::path& path)
{
    return util::StringUtils::ToLower(util::path_util::ToUtf8(path));
}

/// @brief 旧プロジェクトで ID が未設定でも出力先と製品名に依存しない保存先を決める。
std::string StableProjectId(std::string_view name)
{
    // FNV-1a の計算を固定し、標準ライブラリ更新時も同じ名前から同じ ID を得る。
    auto hash = util::FNV1A_64_OFFSET_BASIS;
    for (const unsigned char byte : name) {
        hash = util::Fnv1aMixByte(hash, byte);
    }
    return "project-" + std::to_string(hash);
}

/// @brief SDK のコンパイル専用ファイルとシンボルを判定し、ゲームの依存 DLL とメタデータは残す。
bool IsManagedBuildFile(const std::filesystem::path& relative)
{
    const auto name = LowerUtf8(relative.filename());
    return name.ends_with(".pdb") || name.ends_with(".props") || name.ends_with(".targets")
        || name == "fbzz.scriptapi.xml" || name.starts_with("fbzz.scriptgenerator.")
        || name.starts_with("fbzz.managedbuildtasks.");
}

/// @brief ホストの依存ファイルはサブディレクトリ構造を保ち、開発用ツールを除いて同期する。
bool CopyManagedHost(const std::filesystem::path& source, const std::filesystem::path& destination,
                     bool strip, std::string& reason)
{
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(source, error);
    for (; !error && iterator != std::filesystem::recursive_directory_iterator{}; iterator.increment(error)) {
        const auto status = iterator->symlink_status(error);
        if (error || std::filesystem::is_symlink(status)) {
            reason = "Managed Host package contains an inaccessible entry or symbolic link.";
            return false;
        }
        const auto relative = iterator->path().lexically_relative(source);
        if (!std::filesystem::is_regular_file(status) || (strip && IsManagedBuildFile(relative))) {
            continue;
        }
        if (!util::file_io::CopyFile(iterator->path(), destination / relative)) {
            reason = "Managed Host copy failed: " + util::path_util::ToUtf8(relative);
            return false;
        }
    }
    if (error) {
        reason = "Cannot enumerate Managed Host package: " + error.message();
        return false;
    }
    return true;
}

/// @brief ファイルの SHA256 を求める。
/// @param[in] path 対象のファイルのパス。
/// @param[out] result 16 進文字列にした SHA256。
/// @return 求められたら true。
/// @note Windows 7 以降の CNG 管理バッファを使い、SHA256 の所有権をこの関数へ閉じる。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/bcrypt/nf-bcrypt-bcryptcreatehash BCryptCreateHash buffer ownership
bool FileSha256(const std::filesystem::path& path, std::string& result)
{
    std::vector<std::uint8_t> bytes;
    if (!util::file_io::ReadBinary(path, bytes)) {
        return false;
    }
    struct HashHandles {
        BCRYPT_ALG_HANDLE algorithm = nullptr; ///< BCrypt のハッシュアルゴリズムのハンドル。
        BCRYPT_HASH_HANDLE hash = nullptr; ///< BCrypt のハッシュオブジェクトのハンドル。
        /// @brief ハッシュオブジェクトとアルゴリズムのハンドルを解放する。
        ~HashHandles()
        {
            if (hash) {
                BCryptDestroyHash(hash);
            }
            if (algorithm) {
                BCryptCloseAlgorithmProvider(algorithm, 0);
            }
        }
    } handles;
    if (BCryptOpenAlgorithmProvider(&handles.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
        BCryptCreateHash(handles.algorithm, &handles.hash, nullptr, 0, nullptr, 0, 0) < 0) {
        return false;
    }
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto size = static_cast<ULONG>(std::min<std::size_t>(bytes.size() - offset, 1024 * 1024));
        if (BCryptHashData(handles.hash, bytes.data() + offset, size, 0) < 0) {
            return false;
        }
        offset += size;
    }
    std::array<std::uint8_t, 32> digest{};
    if (BCryptFinishHash(handles.hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
        return false;
    }
    constexpr char HEX[] = "0123456789abcdef";
    result.clear();
    for (const auto value : digest) {
        result.push_back(HEX[value >> 4]);
        result.push_back(HEX[value & 15]);
    }
    return true;
}

/// @brief 配布物に入れないファイルか判定する。
/// @param[in] relative Assets/ からの相対パス。
/// @return 入れないなら true。
/// @note .hlsl / .hlsli を残すのは、ShaderDependencyTracker が本体または include 先を見失うと CSO を stale と判定し、実行時の再コンパイルへ落ちるため。.meta を残すのは、AssetDatabase の GUID 索引が .meta から作られ、落とすと guid: 参照がすべて切れるため。
bool IsEditorOnlyAsset(const std::filesystem::path& relative)
{
    if (relative.begin() != relative.end()) {
        const std::string topDir = LowerUtf8(*relative.begin());
        // EditorConfig (レイアウト/個人設定/Play退避)・Scripts (原本、ランタイムは
        // コンパイル済みのみ読む)・Docs (孤児 meta を防ぐ) は拡張子でなく置き場ごと
        // 落とす。.playmode_snapshot.scene のように拡張子だけでは配布可否を区別できない。
        if (topDir == "editorconfig" || topDir == "scripts" || topDir == "docs") {
            return true;
        }
    }

    // "_" で始まるフォルダ/ファイルは作業用の置き場として配布から外す。DCC の原本と
    // 退避コピーが Assets に同居し (GreenWare の Assets/_src だけで 4.5GB = 97%)、
    // 拡張子だけでは規則が増えるたび漏れるため、置き場の名前を正の規約にする。
    for (const std::filesystem::path& component : relative) {
        const std::string name = LowerUtf8(component);
        if (!name.empty() && name.front() == '_') {
            return true;
        }
    }

    const std::string ext = LowerUtf8(relative.extension());
    static constexpr std::array kSourceExts = std::to_array<const char*>({
        ".hpp", ".h", ".cpp", ".c", ".inl", ".md", ".pdb", ".ilk", ".tlog",
        ".bat", ".cmd", ".ps1", ".py", ".sh", ".sln", ".vcxproj", ".filters", ".user",
        // DCC の原本と作業ファイル。ランタイムが読む形式ではない。
        ".blend", ".blend1", ".blend2", ".psd", ".xcf", ".npz",
    });
    if (std::find(kSourceExts.begin(), kSourceExts.end(), ext) != kSourceExts.end()) {
        return true;
    }

    // 編集ツールが原本の隣へ残す退避コピー (Boss.fbx.bak / Stage_02.scene.bak 等)。
    static constexpr std::array kBackupExts = std::to_array<const char*>({
        ".bak", ".tmp", ".orig", ".rej",
    });
    if (std::find(kBackupExts.begin(), kBackupExts.end(), ext) != kBackupExts.end()) {
        return true;
    }

    const std::string name = LowerUtf8(relative.filename());
    if (name == "thumbs.db" || name == ".ds_store") {
        return true;
    }
    // シェーダーコンパイルのログ (compile_log.txt / compile_ui_log.txt)
    return ext == ".txt" && name.rfind("compile_", 0) == 0;
}

/// @brief 配布物へコピーしないファイルか判定する。.meta は本体の扱いに従う。
/// @param[in] absPath 対象の絶対パス。
/// @param[in] relative Assets/ からの相対パス。
/// @return コピーしないなら true。
/// @note .meta は本体 (ファイルでもフォルダでも) の扱いに従わせる。本体を配布物へ入れないのに .meta だけ入れると、配布先で本体を失った孤児になり、AssetDatabase が起動時に削除しにいく。配布先ディレクトリへの書き込みが発生するうえ、索引の警告も無意味に増える。
bool ShouldSkipAsset(const std::filesystem::path& absPath, const std::filesystem::path& relative)
{
    if (LowerUtf8(relative.extension()) != ".meta") {
        return IsEditorOnlyAsset(relative);
    }

    std::filesystem::path companionAbs = absPath;
    companionAbs.replace_extension();
    std::error_code ec;
    // 原本は変更せず、実体がないと確定したサイドカーだけを配布対象から外す。
    if (!std::filesystem::exists(companionAbs, ec)) {
        return !ec;
    }

    std::filesystem::path companionRel = relative;
    companionRel.replace_extension();
    return IsEditorOnlyAsset(companionRel);
}

/// @brief 配布元を走査し、元ファイルとコピー先の起点からの相対パスを渡す。
/// @param[in] sourceRoot 列挙する配布元のフォルダー。
/// @param[in,out] reason 最初の列挙エラーを保持し、以降のフォルダーの走査を止める。
/// @param[in] visit コピー可能な通常ファイルを受け取る処理。
template <typename Visitor>
void VisitPackageFiles(const std::filesystem::path& sourceRoot, std::string& reason, Visitor visit)
{
    if (!reason.empty()) {
        return;
    }

    // 読み取れないファイルやリンクを無視して不完全な配布物を公開しない。
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(sourceRoot, error);
    const std::filesystem::recursive_directory_iterator end;
    for (; !error && iterator != end; iterator.increment(error)) {
        const auto& source = iterator->path();
        const DWORD attributes = GetFileAttributesW(source.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            reason = "Cannot package an unreadable or redirected path: " + util::path_util::ToUtf8(source);
            return;
        }
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }

        const auto relative = source.lexically_relative(sourceRoot);
        if (relative.empty() || relative.has_root_path() || *relative.begin() == L"..") {
            reason = "Invalid package file path: " + util::path_util::ToUtf8(source);
            return;
        }
        visit(source, relative);
    }
    if (error) {
        reason = "Failed to enumerate " + util::path_util::ToUtf8(sourceRoot) + ": " + error.message();
    }
}

/// @brief 配布対象を判定し、ログに出す除外件数を理由別に集計する。
struct PackageTreeStats {
    size_t filtered = 0; ///< 開発用ファイルとして除外した数。
    size_t shadowed = 0; ///< プロジェクト側に同じ相対パスがあり除外した数。

    /// @brief 既存のストリームキャッシュを除き、開発用とプロジェクト優先の判定を順に行う。
    bool ShouldCopy(const std::filesystem::path& source, const std::filesystem::path& relative,
                    bool applyFilter, const std::filesystem::path& shadowRoot)
    {
        // 配布先の元画像に合わせて再生成するため、既存のストリームキャッシュはコピーしない。
        if (LowerUtf8(source.extension()) == ".fztc") {
            return false;
        }
        if (applyFilter && ShouldSkipAsset(source, relative)) {
            ++filtered;
            return false;
        }
        if (!shadowRoot.empty() && util::file_io::Exists(shadowRoot / relative)) {
            ++shadowed;
            return false;
        }
        return true;
    }
};

} // namespace

bool BuildPipeline::ValidateRuntimePackage(const std::filesystem::path& exePath,
    const std::filesystem::path& sdkRoot, const std::string& configuration,
    bool finalDistribution, std::string& reason, bool* dx12Enabled, const std::filesystem::path& structuredRoot)
{
    if (dx12Enabled) {
        *dx12Enabled = false;
    }

    // 共有 SDK があれば SDK の契約を使い、同梱構成では実行ファイル隣のマニフェストを読む。
    const auto runtimeDir = exePath.parent_path();
    const auto sdkManifest = sdkRoot / L"fbzz-sdk.toml";
    const bool sharedSdk = !sdkRoot.empty() && util::file_io::Exists(sdkManifest);
    const auto metadata = structuredRoot.empty() ? runtimeDir : util::package_layout::Manifest(structuredRoot);
    const auto licenses = structuredRoot.empty() ? runtimeDir / L"EngineLicenses" : util::package_layout::Licenses(structuredRoot);
    const auto manifestPath = sharedSdk ? sdkManifest : metadata / L"fbzz-runtime.toml";
    std::string manifestText;
    if (!util::file_io::ReadText(manifestPath, manifestText)) {
        reason = "Runtime manifest not found: " + util::path_util::ToUtf8(manifestPath);
        return false;
    }
    const auto parsed = toml::parse(manifestText);
    if (!parsed || parsed.table()["sdk"]["schema"].value_or(0) != 2) {
        reason = "Unsupported runtime manifest schema: " + util::path_util::ToUtf8(manifestPath);
        return false;
    }
    const auto& manifest = parsed.table();

    // SDK では選択された構成の検証結果が現在のランタイムと同じ版を指すか確かめる。
    if (sharedSdk) {
        const auto fingerprint = manifest["runtime"]["fingerprint"].value_or(std::string{});
        const auto record = manifest["configurations"][configuration];
        const bool validatedConfiguration = fingerprint.size() == 64 && record["validated"].value_or(false)
            && record["fingerprint"].value_or(std::string{}) == fingerprint;
        if (!validatedConfiguration) {
            reason = "SDK configuration is not validated for its runtime contract: " + configuration;
            return false;
        }
    }

    // DirectX 12 が無効な構成では、Agility SDK と DXC の同梱物を要求しない。
    const auto manifestDx12Enabled = manifest["runtime"]["dx12_enabled"].value<bool>();
    if (!manifestDx12Enabled) {
        reason = "Runtime manifest dx12_enabled is missing";
        return false;
    }
    if (dx12Enabled) {
        *dx12Enabled = *manifestDx12Enabled;
    }
    if (!*manifestDx12Enabled) {
        return true;
    }

    // Agility SDK の版とロード先を照合した後、実際にパッケージへ置かれたファイルを調べる。
    const bool validAgilityRuntime = manifest["runtime"]["agility_sdk_version"].value_or(0) > 0
        && manifest["runtime"]["agility_path"].value_or(std::string{}) == ".\\D3D12\\"
        && !manifest["runtime"]["agility_package"].value_or(std::string{}).empty()
        && !manifest["runtime"]["core_file_version"].value_or(std::string{}).empty();
    if (!validAgilityRuntime) {
        reason = "Runtime manifest Agility version or path contract is invalid";
        return false;
    }
    if (!renderer::ValidateGraphicsRuntimePackage(exePath, reason)) {
        return false;
    }
    std::vector<std::pair<std::filesystem::path, std::string>> required = {
        { L"D3D12/D3D12Core.dll", "core_sha256" },
        { L"dxcompiler.dll", "dxc_compiler_sha256" }, { L"dxil.dll", "dxc_validator_sha256" },
    };
    if (!finalDistribution && configuration != "Release") {
        required.emplace_back(L"D3D12/d3d12SDKLayers.dll", "layers_sha256");
    }
    if (finalDistribution && util::file_io::Exists(runtimeDir / L"D3D12/d3d12SDKLayers.dll")) {
        reason = "Final distribution must exclude D3D12/d3d12SDKLayers.dll";
        return false;
    }
    for (const auto& [relativePath, hashField] : required) {
        const auto file = runtimeDir / relativePath;
        if (!util::file_io::Exists(file)) {
            reason = "Required runtime file not found: " + util::path_util::ToUtf8(file);
            return false;
        }
        const auto expectedHash = manifest["runtime"][hashField].value_or(std::string{});
        if (expectedHash.size() != 64) {
            reason = "Runtime manifest hash is invalid: " + hashField;
            return false;
        }
        if (finalDistribution) {
            std::string actualHash;
            if (!FileSha256(file, actualHash) || actualHash != expectedHash) {
                reason = "Runtime SHA256 mismatch: " + util::path_util::ToUtf8(file);
                return false;
            }
        }
    }

    // 配布に同梱する通知文書も照合する。最終配布では実ファイルのハッシュまで確認する。
    for (const auto& [package, notices] : std::vector<std::pair<std::wstring, std::vector<std::wstring>>>{
        { L"AgilitySDK", { L"LICENSE", L"LICENSE.txt", L"LICENSE-CODE.txt", L"VERSION", L"distributable files.txt" } },
        { L"DXC", { L"LICENSE", L"LICENCE-MIT.txt", L"LICENSE-LLVM.txt", L"LICENSE-MS.txt", L"VERSION" } },
        { L"WinPixEventRuntime", { L"LICENSE", L"VERSION", L"ThirdPartyNotices.txt" } },
    }) {
        for (const auto& name : notices) {
            const auto file = licenses / package / name;
            if (!util::file_io::Exists(file)) {
                reason = "Required runtime notice not found: " + util::path_util::ToUtf8(file);
                return false;
            }
            if (finalDistribution) {
                const auto relative = std::filesystem::path(L"share/fbzz/licenses") / package / name;
                const auto expectedHash = sharedSdk
                    ? manifest["files"][configuration][relative.generic_string()].value_or(std::string{})
                    : manifest["notices"][(std::filesystem::path(package) / name).generic_string()].value_or(std::string{});
                std::string actualHash;
                if (expectedHash.size() != 64 || !FileSha256(file, actualHash) || actualHash != expectedHash) {
                    reason = "Runtime notice SHA256 mismatch: " + util::path_util::ToUtf8(file);
                    return false;
                }
            }
        }
    }
    return true;
}

/// @note 開始 / 進行

void BuildPipeline::Start(const BuildSettings& settings,
                          const std::string& projectRoot,
                          const std::string& buildRoot,
                          const std::string& targetName,
                          const std::string& engineRoot,
                          bool runAfterBuild)
{
    if (m_state == State::Running) {
        return;
    }
    CleanupOwnedTemp();
    m_settings          = settings;
    m_projectRoot       = projectRoot;
    m_buildRoot         = buildRoot;
    m_engineRoot        = engineRoot;
    m_targetName        = targetName.empty() ? "SandboxStandalone" : targetName;
    m_runtimeConfiguration = settings.developmentBuild ? "Development" : "Release";
    m_runAfterBuild     = runAfterBuild;

    m_state         = State::Running;
    m_step          = Step::Compile;
    m_progress      = 0.0f;
    m_status        = "Starting build...";
    m_error.clear();
    m_copyJobs.clear();
    m_copyIdx     = 0;
    m_compileStarted = false;
    m_managedCompileStarted = false;
    m_managedProject.clear();
    m_managedHostDirectory.clear();
    m_managedOutput.clear();
    m_exeSrcPath.clear();

    m_outputDir  = util::package_layout::NormalizeDirectory(settings.ResolveOutputPath(projectRoot));
    m_tmpDir.clear();
    m_tmpOwned = false;

    // 置換先を検査してから、時間のかかるコンパイルに進む。
    std::string outputReason;
    if (!m_settings.ValidateOutputPath(m_projectRoot, outputReason)) {
        // まだ作っていない。SetFailed の後始末対象にしない
        m_tmpDir.clear();
        SetFailed("Invalid output directory: " + outputReason);
        return;
    }

    ResolveProjectLayout();
    const auto relativeSettings = util::path_util::FromUtf8(m_settingsRelPath);
    if (relativeSettings.has_root_path()
        || std::find(relativeSettings.begin(), relativeSettings.end(), L"..") != relativeSettings.end()) {
        SetFailed("Settings must be inside the project.");
        return;
    }

    FBZZ_LOG_INFO("BuildPipeline: Start → %s", util::path_util::ToUtf8(m_outputDir).c_str());
}

void BuildPipeline::Tick()
{
    if (m_state != State::Running) {
        return;
    }
    if (m_step == Step::CompileManaged) {
        TickManagedBuild();
        return;
    }

    // Compile は CMake 子プロセスが複数フレーム継続するため、専用処理で状態を監視する。
    if (m_step == Step::Compile) {
        if (!m_compileStarted) {
            ToolchainLocator::Result toolchain = ToolchainLocator::Locate(util::path_util::FromUtf8(m_buildRoot));
            if (!toolchain.found) {
                SetFailed("RuntimeBuild toolchain not found: " + toolchain.error);
                return;
            }

            Compiler::Config config;
            config.cmakeExe      = toolchain.cmakeExe;
            config.buildDir      = toolchain.buildDir;
            // Build Settings の Development Build は CMake の Development 構成に対応する。
            // Debug を使うと Development 用に配置された EXE/DLL とずれてパッケージングに失敗する。
            config.exePath       = m_settings.developmentBuild
                ? (!toolchain.exeDevelopment.empty() ? toolchain.exeDevelopment : toolchain.exeDebug)
                : toolchain.exeRelease;
            config.target        = m_targetName;
            // ゲーム側 CMakeLists は FBZZ_SDK_ROOT が無いと configure で落ちる。
            // ビルド中に ZERO_CHECK が再 configure を走らせても SDK を見失わせない。
            config.sdkRoot       = m_engineRoot;
            config.configuration = m_settings.developmentBuild
                ? (!toolchain.exeDevelopment.empty() ? "Development" : "Debug")
                : "Release";
            m_runtimeConfiguration = config.configuration;

            FBZZ_LOG_DEBUG("BuildPipeline: cmake=%s build=%s target=%s config=%s",
                util::path_util::ToUtf8(config.cmakeExe).c_str(),
                util::path_util::ToUtf8(config.buildDir).c_str(),
                config.target.c_str(),
                config.configuration.c_str());

            if (!m_compiler.Start(config)) {
                SetFailed("Failed to start RuntimeBuild compiler.");
                return;
            }
            m_exeSrcPath = config.exePath;
            m_status    = "Compiling " + m_targetName + "...";
            m_progress  = 0.02f;
            m_compileStarted = true;
            return;
        }

        m_compiler.Tick();
        m_status = "Compiling " + m_targetName + "...";
        m_progress = 0.04f;

        if (m_compiler.GetState() == Compiler::State::Done) {
            m_exeSrcPath = m_compiler.GetOutputExePath();
            FBZZ_LOG_DEBUG("BuildPipeline: compile done → %s", util::path_util::ToUtf8(m_exeSrcPath).c_str());
            m_step = Step::PrepareTempDir;
        } else if (m_compiler.GetState() == Compiler::State::Failed) {
            SetFailed("RuntimeBuild compile failed. Exit code: " + std::to_string(m_compiler.GetExitCode()));
        } else if (m_compiler.GetState() == Compiler::State::Cancelled) {
            SetFailed("RuntimeBuild compile was cancelled.");
        }
        return;
    }

    // CopyFiles は 1 Tick = 1 ファイルで処理する
    if (m_step == Step::CopyFiles) {
        if (!TickCopyOneFile()) {
            // 全ファイルコピー完了 → 次ステップへ
            m_step = Step::CopyProjectFiles;
        }
        return;
    }

    // それ以外のステップは 1 Tick = 1 ステップで完了する
    if (!ExecuteStep()) {
        // ExecuteStep 内で SetFailed() 呼び済み
        return;
    }

    m_step = static_cast<Step>(static_cast<int>(m_step) + 1);

    static constexpr const char* kStepNames[] = {
        "Compile", "PrepareTempDir", "CompileManaged", "CopyExecutable", "ApplyIcon", "CopyDlls",
        "EnumerateFiles", "CopyFiles", "CopyProjectFiles", "WriteManifest", "CommitOutput", "Done"
    };
    const int stepIdx = static_cast<int>(m_step);
    if (stepIdx >= 0 && stepIdx < static_cast<int>(std::size(kStepNames)))
        FBZZ_LOG_DEBUG("BuildPipeline: step → %s", kStepNames[stepIdx]);

    // EnumerateFiles 完了後 → CopyFiles のカーソルを初期化する
    if (m_step == Step::CopyFiles) {
        BeginEnumerateFiles();
    }

    if (m_step == Step::Done) {
        m_state    = State::Done;
        m_progress = 1.0f;
        m_status   = "Build complete";
        FBZZ_LOG_INFO("BuildPipeline: Done → %s", util::path_util::ToUtf8(m_outputDir).c_str());
    }
}

void BuildPipeline::TickManagedBuild()
{
    if (!m_managedCompileStarted) {
        std::string diagnostic;
        const auto root = util::path_util::FromUtf8(m_projectRoot);
        if (!scene::FindManagedGameProject(root, m_managedProject, diagnostic)) {
            SetFailed(diagnostic);
            return;
        }
        if (m_managedProject.empty()) {
            m_step = Step::CopyExecutable;
            return;
        }
        const std::array<std::filesystem::path, 3> hosts{
            m_exeSrcPath.parent_path() / L"Managed",
            util::path_util::FromUtf8(m_engineRoot) / L"bin" / m_runtimeConfiguration / L"Managed",
            util::dir_util::GetExecutableDirectory() / L"Managed"
        };
        for (const auto& host : hosts) {
            std::error_code error;
            if (std::filesystem::is_regular_file(host / L"Fbzz.ManagedHost.dll", error) && !error) {
                m_managedHostDirectory = host;
                break;
            }
        }
        if (m_managedHostDirectory.empty()) {
            SetFailed("Managed Host package was not found for " + m_runtimeConfiguration);
            return;
        }
        std::filesystem::path entry = FindManagedBuildEntry(util::path_util::FromUtf8(m_engineRoot));
        if (entry.empty()) {
            entry = FindManagedBuildEntry(root);
        }
        if (entry.empty()) {
            SetFailed("C# packaging requires Tools/AgentBuild.ps1");
            return;
        }
        const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        m_managedOutput = root / L"Library" / L"ManagedPackage" / m_runtimeConfiguration / ("generation-" + std::to_string(stamp));
        Compiler::Config config;
        config.commandLine = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + entry.wstring()
            + L"\" managed-build \"" + m_managedProject.wstring() + L"\" -ManagedOutputDirectory \"" + m_managedOutput.wstring()
            + L"\" -Preset " + (m_runtimeConfiguration == "Release" ? L"release" : m_runtimeConfiguration == "Debug" ? L"debug" : L"development")
            + L" -ManagedApiPath \"" + (m_managedHostDirectory / L"Fbzz.ScriptApi.dll").wstring() + L"\"";
        config.workingDirectory = entry.parent_path().parent_path();
        m_compiler.Reset();
        if (!m_compiler.Start(config)) {
            SetFailed("C# package build could not start");
            return;
        }
        m_managedCompileStarted = true;
        m_status = "Compiling C# game...";
        return;
    }
    m_compiler.Tick();
    const Compiler::State state = m_compiler.GetState();
    if (state == Compiler::State::Building) {
        return;
    }
    if (state != Compiler::State::Done) {
        SetFailed("C# package build failed (" + std::to_string(m_compiler.GetExitCode()) + "): " + m_compiler.GetLog());
        return;
    }
    const auto assembly = m_managedOutput / (m_managedProject.stem().wstring() + L".dll");
    scene::ManagedScriptRuntime& runtime = scene::ManagedScriptRuntime::Instance();
    std::string discovery;
    std::string diagnostic;
    if (!runtime.Initialize(m_managedHostDirectory) || !runtime.DiscoverSourceCatalog(assembly, discovery)) {
        SetFailed("C# package metadata discovery failed: " + runtime.LastDiagnostic());
        return;
    }
    if (!PrepareManagedScriptManifest(util::path_util::FromUtf8(m_projectRoot), assembly, discovery, diagnostic)
        || !scene::ValidateManagedGameFiles(assembly, diagnostic)) {
        SetFailed("C# package metadata rejected: " + diagnostic);
        return;
    }
    m_step = Step::CopyExecutable;
    m_progress = 0.08f;
}

bool BuildPipeline::CopyManagedPackage(std::string& diagnostic)
{
    if (m_managedProject.empty()) {
        return true;
    }
    const auto paths = PackagePaths::For(m_tmpDir, m_settings);
    const auto destination = paths.runtime.parent_path() / L"Managed";
    if (!CopyManagedHost(m_managedHostDirectory, destination, m_settings.stripEditorAssets, diagnostic)) {
        return false;
    }
    // framework-dependent 配布に compiler/analyzer は不要。常駐 API はゲーム出力のコピーで置き換えない。
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(m_managedOutput, error);
    if (error) {
        diagnostic = "Managed game output could not be enumerated";
        return false;
    }
    for (; iterator != std::filesystem::recursive_directory_iterator(); iterator.increment(error)) {
        if (error) {
            break;
        }
        if (iterator->is_symlink(error)) {
            diagnostic = "Managed output must not contain symbolic links";
            return false;
        }
        if (error) {
            break;
        }
        if (!iterator->is_regular_file(error)) {
            continue;
        }
        if (error) {
            break;
        }
        const std::filesystem::path relative = iterator->path().lexically_relative(m_managedOutput);
        if (m_settings.stripEditorAssets && IsManagedBuildFile(relative)) {
            continue;
        }
        const std::string name = util::path_util::ToUtf8(relative.filename());
        if (name.starts_with("Fbzz.ScriptApi.") || name.starts_with("Fbzz.ManagedHost.") || name.starts_with("Fbzz.ScriptGenerator.")) {
            continue;
        }
        if (!util::dir_util::EnsureParentDirectory(destination / relative)
            || !util::file_io::CopyFile(iterator->path(), destination / relative)) {
            diagnostic = "Managed game dependency could not be copied: " + relative.generic_string();
            return false;
        }
    }
    if (error) {
        diagnostic = "Managed dependency enumeration failed: " + error.message();
        return false;
    }
    const auto assembly = destination / (m_managedProject.stem().wstring() + L".dll");
    if (!scene::ValidateManagedGameFiles(assembly, diagnostic)) {
        return false;
    }
    toml::table manifest;
    manifest.insert("schema_version", 1);
    manifest.insert("assembly", util::path_util::ToUtf8(assembly.filename()));
    manifest.insert("configuration", m_runtimeConfiguration);
    std::ostringstream text;
    text << manifest;
    if (!util::file_io::WriteText(destination / L"game.managed.toml", text.str())) {
        diagnostic = "Managed game manifest could not be written";
        return false;
    }
    return true;
}

void BuildPipeline::Reset()
{
    if (m_state == State::Running) {
        return;
    }
    CleanupOwnedTemp();
    m_state    = State::Idle;
    m_progress = 0.0f;
    m_status.clear();
    m_error.clear();
}

void BuildPipeline::Cancel()
{
    if (m_state != State::Running) {
        return;
    }
    if (m_step == Step::Compile || m_step == Step::CompileManaged) {
        m_compiler.Cancel();
    }
    SetFailed("Build cancelled.");
}

std::string BuildPipeline::GetOutputExePath() const
{
    const auto exePath = PackagePaths::For(m_outputDir, m_settings).entry;
    return util::path_util::ToUtf8(exePath);
}

std::string BuildPipeline::GetOutputDir() const
{
    return util::path_util::ToUtf8(m_outputDir);
}

/// @note プロジェクト構成の解決

void BuildPipeline::ResolveProjectLayout()
{
    m_settingsRelPath = "ProjectSettings/ProjectSettings.toml";
    m_defaultSceneRel = "Assets/Scenes/Main.scene";
    m_projectId.clear();
    m_startSceneRel.clear();
    m_rendererBackend.clear();

    const std::filesystem::path root = util::path_util::FromUtf8(m_projectRoot);

    // 絶対パスをプロジェクトルート相対 (/ 区切り) に変換する。GameHub Creator が
    // settings_path を絶対パスで書き込むことがあり、そのまま配布物へ入れると
    // 別 PC で解決できないため。
    const auto makeRelative = [&root](const std::string& rawPath) -> std::string {
        if (rawPath.empty()) {
            return rawPath;
        }
        std::filesystem::path p = util::path_util::FromUtf8(rawPath);
        if (!p.is_absolute()) {
            return util::path_util::ToUtf8(p);
        }
        const auto rel = util::path_util::RelativePath(p, root);
        return !rel.empty() ? util::path_util::ToUtf8(rel) : rawPath;
    };

    // standard テンプレートの settings_path は "{{SETTINGS_PATH}}" のまま残る場合が
    // あり、"{{" で始まる値はプレースホルダと判断してデフォルトを使う。
    std::string projectText;
    if (util::file_io::ReadText(root / L".fbzz_proj", projectText)) {
        auto parsed = toml::parse(projectText);
        if (parsed) {
            const auto project = parsed.table()["project"];
            m_projectId = project["project_id"].value_or(std::string{});
            if (!util::package_layout::IsSafeProjectId(m_projectId)) {
                m_projectId = StableProjectId(project["name"].value_or(m_settings.productName));
            }
            const auto settingsPath = parsed.table()["project"]["settings_path"].value<std::string>();
            if (settingsPath && settingsPath->size() >= 2 && settingsPath->rfind("{{", 0) != 0) {
                m_settingsRelPath = makeRelative(*settingsPath);
            }

            const auto defaultScene = parsed.table()["project"]["default_scene"].value<std::string>();
            if (defaultScene && !defaultScene->empty() && defaultScene->rfind("{{", 0) != 0) {
                m_defaultSceneRel = makeRelative(*defaultScene);
            }
        }
    }

    if (m_projectId.empty()) {
        m_projectId = StableProjectId(m_settings.productName);
    }

    // .fbzz_proj の default_scene は実体と拡張子がずれていることがある
    // (GameHub が生成した ".fbzz" のまま等)。そのまま配布物へ書くと
    // ランタイムの開始シーン解決が失敗して起動できない。
    if (!util::file_io::Exists(root / util::path_util::FromUtf8(m_defaultSceneRel))) {
        std::filesystem::path fixed = util::path_util::FromUtf8(m_defaultSceneRel);
        fixed.replace_extension(L".scene");
        if (util::file_io::Exists(root / fixed)) {
            FBZZ_LOG_WARN("BuildPipeline: .fbzz_proj default_scene [%s] does not exist; using [%s]",
                          m_defaultSceneRel.c_str(), util::path_util::ToUtf8(fixed).c_str());
            m_defaultSceneRel = util::path_util::ToUtf8(fixed);
        }
    }

    std::string settingsText;
    if (util::file_io::ReadText(root / util::path_util::FromUtf8(m_settingsRelPath), settingsText)) {
        auto parsed = toml::parse(settingsText);
        if (parsed) {
            // ProjectSettings の renderer は [app] テーブルにあるため先に読む。
            // 旧形式のトップレベルも fallback として読み続ける。
            std::string backend = parsed.table()["app"]["renderer"].value_or(std::string{});
            if (backend.empty()) {
                backend = parsed.table()["renderer"].value_or(std::string{});
            }
            m_rendererBackend = util::StringUtils::ToLower(backend);
            const auto startScene = parsed.table()["runtime"]["start_scene"].value<std::string>();
            if (startScene && !startScene->empty() && startScene->rfind("{{", 0) != 0) {
                m_startSceneRel = makeRelative(*startScene);
            }
        }
    }
}

/// @note ステップ実行

bool BuildPipeline::ExecuteStep()
{
    const auto paths = PackagePaths::For(m_tmpDir, m_settings);
    const bool structured = m_settings.packageLayout == "structured";
    const auto binary = paths.runtime.parent_path();
    switch (m_step) {

    case Step::PrepareTempDir:
        m_status = "Preparing temp directory...";
        {
            std::string reason;
            if (!m_settings.ValidateOutputPath(m_projectRoot, reason)) {
                SetFailed("Invalid output directory before temp creation: " + reason);
                return false;
            }
            if (!CreateOwnedTempDirectory(m_outputDir, m_tmpDir, reason)) {
                SetFailed(reason);
                return false;
            }
            m_tmpOwned = true;
        }
        if (!m_tmpOwned) {
            SetFailed("Temp directory ownership was not established.");
            return false;
        }
        m_progress = 0.05f;
        return true;

    case Step::CopyExecutable: {
        m_status = "Copying executable...";
        if (structured && !util::file_io::CopyFile(PackagePaths::LauncherTemplate(), paths.entry)) {
            SetFailed("Failed to copy FBZZPackageLauncher.exe");
            return false;
        }
        if (!util::file_io::CopyFile(m_exeSrcPath, paths.runtime)) {
            SetFailed("Failed to copy exe: " + util::path_util::ToUtf8(m_exeSrcPath));
            return false;
        }
        m_progress = 0.10f;
        return true;
    }

    case Step::ApplyIcon: {
        m_progress = 0.12f;
        if (m_settings.iconPath.empty()) {
            return true;
        }

        m_status = "Applying icon...";
        const std::filesystem::path icon = m_settings.ResolveIconPath(m_projectRoot);
        if (!util::file_io::Exists(icon)) {
            SetFailed("Icon image not found: " + util::path_util::ToUtf8(icon));
            return false;
        }

        const auto& exe = paths.entry;
        std::string reason;
        // アイコンは «出来上がった exe を見て» しか確認できない。警告で済ませて
        // 既定アイコンのまま配ると、配った後にしか気付けない。
        if (!AppIconWriter::Apply(icon, exe, reason)
            || (structured && !AppIconWriter::Apply(icon, paths.runtime, reason))) {
            SetFailed("Failed to apply icon: " + reason);
            return false;
        }
        FBZZ_LOG_INFO("BuildPipeline: icon applied from %s",
                      util::path_util::ToUtf8(icon).c_str());
        return true;
    }

    case Step::CopyDlls: {
        m_status = "Copying DLLs...";
        const std::filesystem::path exeDir = m_exeSrcPath.parent_path();
        std::string runtimeReason;
        bool dx12Enabled = false;
        if (!ValidateRuntimePackage(m_exeSrcPath, util::path_util::FromUtf8(m_engineRoot),
                                    m_runtimeConfiguration, false, runtimeReason, &dx12Enabled)) {
            SetFailed(runtimeReason);
            return false;
        }
        const std::wstring assimpDLL = m_runtimeConfiguration == "Debug"
            ? L"assimp-vc145-mtd.dll"
            : L"assimp-vc145-mt.dll";

        // ランタイム DLL の内訳を決めるのは SDK のステージング (fbzz_stage_runtime) で、
        // 固定リストで列挙すると SDK が 1 つ増やすたびに配布物だけ欠けるため、
        // exe 隣を丸ごと同期する。
        std::vector<std::filesystem::path> runtimeDlls;
        for (const std::filesystem::path& file : util::dir_util::ListFiles(exeDir)) {
            if (LowerUtf8(file.extension()) != ".dll") {
                continue;
            }
            const auto name = LowerUtf8(file.filename());
            if (name == "d3d12sdklayers.dll" || name == "d3d12core.dll") {
                continue;
            }
            if (!dx12Enabled && (name == "dxcompiler.dll" || name == "dxil.dll" || name == "winpixeventruntime.dll")) {
                continue;
            }
            runtimeDlls.push_back(file);
        }

        // 実行に必須の DLL がないパッケージを成功扱いにしない。黙ってスキップすると
        // Build complete 表示後の起動時にだけ不足が発覚し、原因の工程を特定しにくい。
        std::vector<std::wstring> required = {
            L"imgui.dll", L"FBZZMath.dll", L"FBZZPhysics.dll", L"FBZZFluid.dll", L"FBZZCore.dll", L"FBZZGraphics.dll", L"FBZZEngine.dll", assimpDLL,
        };
        // DX12 は .cso (DXIL) を読むだけの経路でも、頂点入力と MaterialConstants の
        // リフレクションに dxcompiler.dll が要る。無いと DX12Shader::Init が
        // 全シェーダーで失敗し、何も描かれないまま起動する。
        if (dx12Enabled) {
            required.push_back(L"dxcompiler.dll");
            required.push_back(L"dxil.dll");
            required.push_back(L"WinPixEventRuntime.dll");
        }

        for (const std::wstring& dllName : required) {
            const std::filesystem::path src = exeDir / dllName;
            if (!util::file_io::Exists(src)) {
                SetFailed("Required runtime DLL not found: " + util::path_util::ToUtf8(src));
                return false;
            }
        }

        // 取り込んだ PIX イベントのランタイムは、キャプチャを無効にしても SDK の表記を要する。
        if (dx12Enabled) {
            for (const wchar_t* name : { L"LICENSE", L"VERSION", L"ThirdPartyNotices.txt" }) {
                const auto src = exeDir / L"EngineLicenses" / L"WinPixEventRuntime" / name;
                if (!util::file_io::Exists(src)) {
                    SetFailed("Required runtime notice not found: " + util::path_util::ToUtf8(src));
                    return false;
                }
            }
        }

        for (const std::filesystem::path& src : runtimeDlls) {
            if (!util::file_io::CopyFile(src, binary / src.filename())) {
                SetFailed("Failed to copy DLL: " + util::path_util::ToUtf8(src));
                return false;
            }
        }
        if (dx12Enabled) {
            const auto core = exeDir / L"D3D12" / L"D3D12Core.dll";
            if (!util::file_io::CopyFile(core, binary / L"D3D12" / L"D3D12Core.dll")) {
                SetFailed("Failed to copy Agility runtime: " + util::path_util::ToUtf8(core));
                return false;
            }
            // 最終ゲームは Core だけを指定して運び、開発レイヤーや PDB を含めない。
            /// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12Redistributable.html#d3d12-debug-layer
        }
        const auto localManifest = exeDir / L"fbzz-runtime.toml";
        if (util::file_io::Exists(localManifest) &&
            !util::file_io::CopyFile(localManifest, paths.manifest / L"fbzz-runtime.toml")) {
            SetFailed("Failed to copy runtime manifest: " + util::path_util::ToUtf8(localManifest));
            return false;
        }
        FBZZ_LOG_DEBUG("BuildPipeline: copied %zu runtime DLLs", runtimeDlls.size());

        if (!CopyManagedPackage(runtimeReason)) {
            SetFailed(runtimeReason);
            return false;
        }

        m_progress = 0.15f;
        return true;
    }

    case Step::EnumerateFiles:
        // BeginEnumerateFiles() は CopyFiles に遷移した直後に呼ばれるため、
        // ここでは何もしない (ステップ遷移ロジックは Tick() 側が担う)
        m_status   = "Enumerating files...";
        m_progress = 0.18f;
        return true;

    case Step::CopyProjectFiles: {
        m_status = "Copying project files...";

        const std::filesystem::path root = util::path_util::FromUtf8(m_projectRoot);
        const auto makeRelative = [&root](const std::string& rawPath) -> std::string {
            if (rawPath.empty()) {
                return rawPath;
            }
            std::filesystem::path p = util::path_util::FromUtf8(rawPath);
            if (!p.is_absolute()) {
                return util::path_util::ToUtf8(p);
            }
            const auto rel = util::path_util::RelativePath(p, root);
            return !rel.empty() ? util::path_util::ToUtf8(rel) : rawPath;
        };

        // 配布用として明示した説明書だけを利用者の見える場所に置く。
        const auto readme = root / L"Packaging/readme.txt";
        if (structured && util::file_io::Exists(readme) && !util::file_io::CopyFile(readme, m_tmpDir / L"readme.txt")) {
            SetFailed("Failed to copy Packaging/readme.txt");
            return false;
        }

        // ビルド向け最小 .fbzz_proj を書き出す (開発環境固有の絶対パスを除去)
        // 元の .fbzz_proj は engine.root/api_root/script_root 等の開発環境固有の
        // 絶対パスを含み、別 PC では無効になる。ランタイムが読むフィールドだけを
        // 相対パスで書き直す。
        {
            const auto settingsPath = structured ? "../Config/ProjectSettings.toml" : m_settingsRelPath;
            toml::table metadata;
            metadata.insert("project", toml::table{
                { "name", m_settings.productName },
                { "project_id", m_projectId },
                { "settings_path", settingsPath },
                { "default_scene", m_defaultSceneRel }
            });
            std::ostringstream proj;
            proj << metadata;
            const std::filesystem::path dst = paths.content / L".fbzz_proj";
            if (!util::file_io::WriteText(dst, proj.str())) {
                SetFailed("Failed to write .fbzz_proj");
                return false;
            }
        }

        // ProjectSettings を相対パスに修正してコピー
        // default_scene / start_scene が絶対パスで保存されている場合、パースして
        // 絶対パスフィールドのみ相対変換し、それ以外は元の値を保持する。
        {
            const std::filesystem::path src = root / util::path_util::FromUtf8(m_settingsRelPath);
            const auto dst = structured ? util::package_layout::Config(m_tmpDir) / L"ProjectSettings.toml"
                                        : paths.content / util::path_util::FromUtf8(m_settingsRelPath);
            std::string settingsText;
            if (!util::file_io::ReadText(src, settingsText)) {
                SetFailed("Could not read ProjectSettings: " + util::path_util::ToUtf8(src));
                return false;
            }
            auto settingsParsed = toml::parse(settingsText);
            if (!settingsParsed) {
                SetFailed("Invalid ProjectSettings TOML: " + util::path_util::ToUtf8(src));
                return false;
            }
            auto& table = settingsParsed.table();
            const auto normalize = [&table, &makeRelative](const char* section, const char* field) {
                auto* value = table[section][field].as_string();
                if (!value) {
                    return false;
                }
                const auto relative = makeRelative(value->get());
                if (relative == value->get()) {
                    return false;
                }
                value->get() = relative;
                return true;
            };

            // 両方を確認してから書き込む。相対パスだけならコメントと書式を保つ。
            const bool defaultChanged = normalize("project", "default_scene");
            const bool startChanged = normalize("runtime", "start_scene");
            if (defaultChanged || startChanged) {
                std::ostringstream output;
                output << table;
                settingsText = output.str();
            }
            if (!util::file_io::WriteText(dst, settingsText)) {
                SetFailed("Failed to write ProjectSettings: " + util::path_util::ToUtf8(dst));
                return false;
            }
        }

        // 入力バインド (.inputactions) をコピー
        // ProjectSettings.toml と同じディレクトリの Input.inputactions をランタイムが
        // 読む。入れ忘れるとビルドだけ既定バインドに戻る。入力設定自体は任意なので
        // ファイルが無くても失敗にしない。
        {
            const std::filesystem::path settingsDir =
                util::path_util::FromUtf8(m_settingsRelPath).parent_path();
            const std::filesystem::path relative = settingsDir / L"Input.inputactions";
            const std::filesystem::path src = root / relative;
            if (util::file_io::Exists(src)) {
                const auto dst = structured ? util::package_layout::Config(m_tmpDir) / L"Input.inputactions"
                                            : paths.content / relative;
                if (!util::file_io::CopyFile(src, dst)) {
                    SetFailed("Failed to copy input bindings: " + util::path_util::ToUtf8(src));
                    return false;
                }
            }
        }

        // Assets の外に置かれたシーンを拾う
        // Assets 配下のシーンは CopyFiles で既にコピー済み。ここが効くのは Build
        // Settings に Assets 外の絶対パス/別ディレクトリを足した場合だけ。
        {
            std::vector<std::string> scenesToCopy = m_settings.EnabledScenes();
            const auto autoAdd = [&scenesToCopy](const std::string& scene) {
                if (scene.empty() || scene.rfind("{{", 0) == 0) {
                    return;
                }
                const bool already = std::any_of(scenesToCopy.begin(), scenesToCopy.end(),
                    [&scene](const std::string& s) { return s == scene; });
                if (!already) {
                    scenesToCopy.push_back(scene);
                }
            };
            autoAdd(m_startSceneRel);
            autoAdd(m_defaultSceneRel);

            for (const auto& scenePath : scenesToCopy) {
                const std::filesystem::path src = root / util::path_util::FromUtf8(scenePath);
                const auto relative = util::path_util::FromUtf8(scenePath);
                if (relative.has_root_path() || std::find(relative.begin(), relative.end(), L"..") != relative.end()) {
                    SetFailed("Scene must be inside the project: " + scenePath);
                    return false;
                }
                const std::filesystem::path dst = paths.content / relative;
                if (!util::file_io::Exists(src)) {
                    // シーンが見つからなくてもビルドは続行する (警告のみ)
                    FBZZ_LOG_WARN("BuildPipeline: scene not found, skipping: %s", util::path_util::ToUtf8(src).c_str());
                    continue;
                }
                // CopyFiles でコピー済み
                if (util::file_io::Exists(dst)) {
                    continue;
                }
                if (!util::file_io::CopyFile(src, dst)) {
                    SetFailed("Failed to copy scene: " + util::path_util::ToUtf8(src));
                    return false;
                }
            }
        }

        // 配布から作業用フォルダーを除外した場合でも、開始シーンの欠落は成功扱いにしない。
        const auto& initialScene = m_startSceneRel.empty() ? m_defaultSceneRel : m_startSceneRel;
        if (!util::file_io::Exists(paths.content / util::path_util::FromUtf8(initialScene))) {
            SetFailed("Start scene missing from the package: " + initialScene);
            return false;
        }
        m_progress = 0.94f;
        return true;
    }

    case Step::WriteManifest: {
        m_status = "Writing manifest...";
        std::string runtimeReason;
        const auto structuredRoot = structured ? m_tmpDir : std::filesystem::path{};
        if (!ValidateRuntimePackage(paths.runtime, util::path_util::FromUtf8(m_engineRoot),
                                    m_runtimeConfiguration, true, runtimeReason, nullptr, structuredRoot)) {
            SetFailed(runtimeReason);
            return false;
        }
        // game.manifest.toml: 製品名・バージョン・ビルド構成を書き出す。出来上がった
        // 配布物だけを見てどの構成/バックエンドで焼いたか判別できるようにする。
        // ランタイムは development フラグを読む。
        std::ostringstream ss;
        ss << "product_name   = \"" << m_settings.productName << "\"\n";
        ss << "version        = \"" << m_settings.version     << "\"\n";
        // 版は CMake の project(VERSION) から FBZZSDK.cmake が FBZZEditor へ注入する。直書きするとリリースごとに食い違う。
        ss << "engine_version = \"" << FBZZ_ENGINE_VERSION_STRING << "\"\n";
        ss << "build_date     = \"" << TodayString()          << "\"\n";
        ss << "development    = " << (m_settings.developmentBuild ? "true" : "false") << "\n";
        ss << "configuration  = \"" << m_runtimeConfiguration << "\"\n";
        if (!m_rendererBackend.empty()) {
            ss << "renderer       = \"" << m_rendererBackend << "\"\n";
        }

        ss << "layout = \"" << m_settings.packageLayout << "\"\n";
        ss << "project_id = \"" << m_projectId << "\"\n";
        const auto dst = paths.manifest / L"game.manifest.toml";
        if (!util::file_io::WriteText(dst, ss.str())) {
            SetFailed("Failed to write game.manifest.toml");
            return false;
        }
        if (m_settings.generateBuildReport && !WritePackageReport(m_tmpDir, m_settings, m_runtimeConfiguration, runtimeReason)) {
            SetFailed(runtimeReason);
            return false;
        }
        m_progress = 0.96f;
        return true;
    }

    case Step::CommitOutput: {
        m_status = "Committing output...";
        if (!m_tmpOwned || m_tmpDir.empty()) {
            SetFailed("Temp directory is not owned by this build.");
            return false;
        }
        // ビルド中に出力先が差し替わったり旧版にセーブができたりしていないか、置換直前にも確認する。
        std::string outputReason;
        if (!m_settings.ValidateOutputPath(m_projectRoot, outputReason)) {
            SetFailed("Invalid output directory: " + outputReason);
            return false;
        }
        // 使用中の旧版を部分的に削除しないよう、先に同じ親の専用フォルダーへ移動する。
        std::filesystem::path backup;
        if (util::file_io::Exists(m_outputDir)) {
            if (!CreateOwnedTempDirectory(m_outputDir, backup, outputReason)) {
                SetFailed(outputReason);
                return false;
            }
            if (!util::file_io::Rename(m_outputDir, backup / L"Previous")) {
                static_cast<void>(util::dir_util::RemoveAll(backup));
                SetFailed("Cannot move the previous build. Close the game and retry.");
                return false;
            }
        }
        // 公開失敗時は旧版を戻す。復旧先が占有された場合も退避したファイルを残す。
        if (!util::file_io::Rename(m_tmpDir, m_outputDir)) {
            if (!backup.empty()) {
                if (!util::file_io::Rename(backup / L"Previous", m_outputDir)) {
                    SetFailed("Publishing failed. Previous build retained at " + util::path_util::ToUtf8(backup / L"Previous"));
                    return false;
                }
                static_cast<void>(util::dir_util::RemoveAll(backup));
            }
            SetFailed("Failed to rename output: " + util::path_util::ToUtf8(m_outputDir));
            return false;
        }
        m_tmpOwned = false;
        m_tmpDir.clear();
        if (!backup.empty() && !util::dir_util::RemoveAll(backup)) {
            FBZZ_LOG_WARN("BuildPipeline: previous build cleanup incomplete [%ls]", backup.c_str());
        }
        m_progress = 0.98f;
        return true;
    }

    default:
        return true;
    }
}

/// @note ファイルコピー

void BuildPipeline::BeginEnumerateFiles()
{
    const auto paths = PackagePaths::For(m_tmpDir, m_settings);
    m_copyJobs.clear();
    m_copyIdx = 0;

    const std::filesystem::path root = util::path_util::FromUtf8(m_projectRoot);

    // shadowRoot を渡すと、そこに同じ相対パスのファイルがある分を列挙しない。
    std::string enumerationError;
    const auto enqueueTree = [this, &enumerationError](const std::filesystem::path& srcDir,
                                                      const std::filesystem::path& dstDir,
                                                      bool applyFilter,
                                                      const std::filesystem::path& shadowRoot = {}) {
        PackageTreeStats stats;
        VisitPackageFiles(srcDir, enumerationError, [&](const auto& source, const auto& relative) {
            if (stats.ShouldCopy(source, relative, applyFilter, shadowRoot)) {
                m_copyJobs.push_back({ source, dstDir / relative });
            }
        });
        return stats;
    };

    // 1) プロジェクトの Assets
    const std::filesystem::path assetsDir = asset::ProjectAssetsDirPath(root);
    const size_t skipped =
        enqueueTree(assetsDir, asset::ProjectAssetsDirPath(paths.content), m_settings.stripEditorAssets).filtered;
    if (skipped > 0) {
        FBZZ_LOG_INFO("BuildPipeline: skipped %zu editor-only asset files", skipped);
    }

    // 2) Library/Baked — FBX から焼いた .fzasset/.anim/.skel/.mat の実体。.scene と
    // .animcontroller は `` "guid:<derived>|Library/Baked/..." `` でこれらを参照し、
    // 導出 GUID は Library/Baked の走査でしか索引に載らないため、無いと参照が全部切れる。
    const std::filesystem::path bakedDir = root / L"Library" / L"Baked";
    if (util::file_io::Exists(bakedDir)) {
        enqueueTree(bakedDir, paths.content / L"Library" / L"Baked", false);
    } else {
        FBZZ_LOG_WARN("BuildPipeline: Library/Baked not found; imported models and clips "
                      "will fall back to re-importing the source FBX at runtime");
    }

    // 3) EngineAssets — SDK 共有アセット。既定フォントのようにプロジェクト側に実体を
    // 持たないアセットがあり、AssetManager は exe 隣の EngineAssets/ を engine base
    // path として解決する。AssetManager::ResolvePath は «プロジェクトの Assets/ に
    // 無ければ EngineAssets/ を見る» というフォールバックでプロジェクト側が常に勝つため、
    // 同じ相対パスがプロジェクトにある分は複製を配布物へ入れない。
    const std::filesystem::path engineAssetsDir = m_exeSrcPath.parent_path() / L"EngineAssets";
    if (util::file_io::Exists(engineAssetsDir)) {
        const PackageTreeStats engineStats = enqueueTree(
            engineAssetsDir, paths.content / L"EngineAssets", m_settings.stripEditorAssets, assetsDir);
        if (engineStats.shadowed > 0) {
            FBZZ_LOG_INFO("BuildPipeline: skipped %zu EngineAssets files already provided "
                          "by the project", engineStats.shadowed);
        }
    } else {
        FBZZ_LOG_WARN("BuildPipeline: EngineAssets not found next to the exe; "
                      "assets that only exist in the SDK (default font, etc.) will be missing");
    }

    // ランタイムの表記はアセットではなく、Editor ソースの除去やプロジェクトによる上書きを経ても残さなければならない。
    const std::filesystem::path engineLicensesDir = m_exeSrcPath.parent_path() / L"EngineLicenses";
    if (util::file_io::Exists(engineLicensesDir)) {
        enqueueTree(engineLicensesDir, paths.licenses, false);
    }

    if (!enumerationError.empty()) {
        SetFailed(enumerationError);
        return;
    }
    m_status = "Copying files... (0/" + std::to_string(m_copyJobs.size()) + ")";
}

bool BuildPipeline::TickCopyOneFile()
{
    if (m_copyIdx >= m_copyJobs.size()) {
        return false;
    }

    const CopyJob& job = m_copyJobs[m_copyIdx];
    if (!util::file_io::CopyFile(job.src, job.dst)) {
        SetFailed("Failed to copy file: " + util::path_util::ToUtf8(job.src));
        return false;
    }
    std::string cacheError;
    if (!asset::texturecache::BakeDistributionTexture(util::path_util::ToUtf8(job.dst), cacheError,
                                                     util::path_util::ToUtf8(job.src))) {
        SetFailed("Failed to bake streaming texture: " + cacheError);
        return false;
    }
    ++m_copyIdx;

    // CopyFiles の進捗は全体の 18%〜88% に割り当てる
    const float ratio = m_copyJobs.empty()
        ? 1.0f
        : static_cast<float>(m_copyIdx) / static_cast<float>(m_copyJobs.size());
    m_progress = 0.18f + ratio * 0.70f;
    m_status   = "Copying files... ("
                 + std::to_string(m_copyIdx) + "/"
                 + std::to_string(m_copyJobs.size()) + ")";
    return true;
}

void BuildPipeline::SetFailed(const std::string& reason)
{
    m_state  = State::Failed;
    m_error  = reason;
    m_status = "Error";
    CleanupOwnedTemp();
    FBZZ_LOG_ERROR("BuildPipeline: %s", reason.c_str());
}

bool BuildPipeline::CreateOwnedTempDirectory(const std::filesystem::path& output,
    std::filesystem::path& out, std::string& reason)
{
    reason.clear();
    std::error_code error;
    const auto parent = output.parent_path();
    std::filesystem::create_directories(parent, error);
    if (error) {
        reason = "Failed to create output parent directory: " + error.message();
        return false;
    }
    static std::atomic<std::uint64_t> nextDirectory{ 0 };
    for (int attempt = 0; attempt < 32; ++attempt) {
        const std::wstring suffix = L"_tmp." + std::to_wstring(GetCurrentProcessId())
            + L"." + std::to_wstring(++nextDirectory);
        auto candidate = output;
        candidate += suffix;
        error.clear();
        // 存在確認と作成を分離せず、既存フォルダ・link・別要求に一切触れない。
        if (std::filesystem::create_directory(candidate, error)) {
            out = std::move(candidate);
            return true;
        }
        if (error && error != std::errc::file_exists) {
            reason = "Failed to create owned temp directory: " + error.message();
            return false;
        }
    }
    reason = "No unused package temp directory could be created.";
    return false;
}

void BuildPipeline::CleanupOwnedTemp()
{
    if (!m_tmpOwned || m_tmpDir.empty()) {
        return;
    }
    static_cast<void>(util::dir_util::RemoveAll(m_tmpDir));
    m_tmpOwned = false;
    m_tmpDir.clear();
}

} // namespace fbzz::editor
