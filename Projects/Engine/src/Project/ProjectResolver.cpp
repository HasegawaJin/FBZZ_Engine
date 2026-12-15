/// @file    ProjectResolver.cpp
/// @brief   .fbzz_proj と ProjectSettings から起動対象を解決する実装。
/// @author  Hasegawa Jin
/// @date    2026-06-03
#include <Engine/Project/ProjectResolver.hpp>

#include <Core/Util/FileIO.hpp>
#include <Core/Util/PackageLayout.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>

#include <toml++/toml.hpp>

namespace fbzz {

namespace {

std::filesystem::path ReadTomlRelativePath(const toml::table& table, const char* tableName, const char* key)
{
    const std::string value = table[tableName][key].value_or(std::string{});
    return value.empty() ? std::filesystem::path{} : std::filesystem::path(util::StringUtils::ToWide(value));
}

bool IsTemplatePlaceholder(const std::filesystem::path& path)
{
    const std::wstring value = path.wstring();
    return value.size() >= 4 && value.rfind(L"{{", 0) == 0;
}

/// 絶対パスが root 直下に存在しない場合 (プロジェクト移動後) に
/// パスの末尾からサフィックスを順に試して root 相対でファイルを探す。
std::filesystem::path ResolvePathUnderRoot(const std::filesystem::path& filePath,
                                           const std::filesystem::path& root)
{
    if (!filePath.is_absolute()) {
        return util::path_util::MakeAbsolute(root / filePath);
    }

    if (util::file_io::Exists(filePath)) {
        return filePath;
    }

    // 移動後プロジェクトの .fbzz_proj に絶対パスが残っていても、末尾成分を root 配下へ寄せて復旧する。
    std::filesystem::path suffix;
    std::filesystem::path p = filePath;
    while (p.has_relative_path()) {
        const auto component = p.filename();
        suffix = suffix.empty() ? component : (component / suffix);
        p = p.parent_path();
        const auto candidate = util::path_util::MakeAbsolute(root / suffix);
        if (util::file_io::Exists(candidate)) {
            return candidate;
        }
    }
    return util::path_util::MakeAbsolute(root / filePath);
}

} // namespace

std::filesystem::path ProjectResolver::FindStandaloneRoot(const std::filesystem::path& binaryDirectory)
{
    const auto binaryDir = util::package_layout::NormalizeDirectory(binaryDirectory);
    const auto packageRoot = util::package_layout::StructuredRootFromBinary(binaryDir);
    if (!packageRoot.empty()) {
        return util::package_layout::Content(packageRoot);
    }

    // 壊れた配布物をプロジェクトの Builds 以下で起動しても、開発中のゲームへ切り替えない。
    const auto candidate = binaryDir.parent_path().parent_path().parent_path();
    if (binaryDir == util::package_layout::Binary(candidate) && util::file_io::Exists(binaryDir / L"GameRuntime.exe")) {
        return {};
    }

    // Flat は実行ファイルと同じ階層、開発版は最大 6 階層の範囲で見つける。
    constexpr int MAX_SEARCH_DEPTH = 6;
    std::filesystem::path dir = binaryDir;
    for (int i = 0; i < MAX_SEARCH_DEPTH && !dir.empty(); ++i) {
        if (util::file_io::Exists(dir / L".fbzz_proj")) {
            return dir;
        }
        dir = dir.parent_path();
    }
    return {};
}

bool ProjectResolver::Resolve(const std::filesystem::path& projectPath)
{
    m_project = {};
    m_errorMessage.clear();

    m_project.root = util::path_util::MakeAbsolute(projectPath);
    if (m_project.root.empty()) {
        m_errorMessage = L"Project path was not specified.\n\n--project <path>";
        return false;
    }
    if (!util::file_io::Exists(m_project.root)) {
        m_errorMessage = L"Project folder was not found.\n\n" + m_project.root.wstring();
        return false;
    }

    m_project.projectFile = m_project.root / L".fbzz_proj";
    std::string projectText;
    if (!util::file_io::ReadText(m_project.projectFile, projectText)) {
        m_errorMessage = L".fbzz_proj could not be read.\n\n" + m_project.projectFile.wstring();
        return false;
    }

    toml::parse_result projectResult = toml::parse(projectText);
    if (!projectResult) {
        m_errorMessage = L".fbzz_proj could not be parsed.\n\n" + m_project.projectFile.wstring();
        return false;
    }

    const toml::table& projectTable = projectResult.table();
    std::filesystem::path settingsPath = ReadTomlRelativePath(projectTable, "project", "settings_path");
    const std::filesystem::path defaultScene = ReadTomlRelativePath(projectTable, "project", "default_scene");
    if (IsTemplatePlaceholder(settingsPath)) {
        settingsPath = L"ProjectSettings/ProjectSettings.toml";
    }
    if (settingsPath.empty()) {
        m_errorMessage = L".fbzz_proj does not define project.settings_path.";
        return false;
    }

    m_project.settingsFile = ResolvePathUnderRoot(settingsPath, m_project.root);
    if (!util::file_io::Exists(m_project.settingsFile)) {
        m_errorMessage = L"ProjectSettings file was not found.\n\n" + m_project.settingsFile.wstring();
        return false;
    }

    std::string settingsText;
    if (!util::file_io::ReadText(m_project.settingsFile, settingsText)) {
        m_errorMessage = L"ProjectSettings file could not be read.\n\n" + m_project.settingsFile.wstring();
        return false;
    }

    toml::parse_result settingsResult = toml::parse(settingsText);
    if (!settingsResult) {
        m_errorMessage = L"ProjectSettings file could not be parsed.\n\n" + m_project.settingsFile.wstring();
        return false;
    }

    const toml::table& settingsTable = settingsResult.table();
    std::filesystem::path scenePath = ReadTomlRelativePath(settingsTable, "runtime", "start_scene");
    if (scenePath.empty()) {
        scenePath = defaultScene;
    }
    if (scenePath.empty()) {
        m_errorMessage = L"Project does not define a start scene.";
        return false;
    }

    m_project.sceneFile = ResolvePathUnderRoot(scenePath, m_project.root);
    if (!util::file_io::Exists(m_project.sceneFile)) {
        m_errorMessage = L"Start scene file was not found.\n\n" + m_project.sceneFile.wstring();
        return false;
    }

    return true;
}

} // namespace fbzz
