/// @file    BuildSettings.cpp
/// @brief   BuildSettings のパス解決と旧形式ファイルの移行読み込み。
/// @author  Hasegawa Jin
/// @date    2026-05-31
#include <Editor/BuildPipeline/BuildSettings.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/PackageLayout.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/StringUtils.hpp>
#include <toml++/toml.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <filesystem>
#include <string>
#include <system_error>

namespace fbzz::editor {

namespace {
/// @note Windows の ordinal ignore-case でパス構成要素を比較し、名前の前方一致を包含扱いしない。
/// @see https://learn.microsoft.com/windows/win32/api/stringapiset/nf-stringapiset-comparestringordinal CompareStringOrdinal の非言語的比較。
bool ContainsOrEquals(const std::filesystem::path& a, const std::filesystem::path& b)
{
    auto left = a.begin();
    auto right = b.begin();
    for (; left != a.end(); ++left, ++right) {
        if (right == b.end() || CompareStringOrdinal(left->c_str(), -1, right->c_str(), -1, TRUE) != CSTR_EQUAL) {
            return false;
        }
    }
    return true;
}

/// @note 既存のリンク先と未作成の末尾を正規化し、検査不能を許可へ変換しない。
/// @see https://learn.microsoft.com/cpp/standard-library/filesystem-functions#weakly_canonical 未作成パスの既存部分を正規化する契約。
bool CanonicalPath(const std::filesystem::path& input, std::filesystem::path& result, std::string& reason)
{
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(input, error);
    if (!error) {
        result = std::filesystem::weakly_canonical(absolute, error).lexically_normal();
    }
    if (error || result.empty()) {
        reason = "Output path could not be resolved: " + error.message();
        return false;
    }
    while (result.has_relative_path() && result.filename().empty()) {
        result = result.parent_path();
    }
    return true;
}

/// @brief 生成した構造化配布だけを再ビルド対象とし、Data の名前だけで置換を許可しない。
bool IsStructuredPackage(const std::filesystem::path& root)
{
    namespace layout = util::package_layout;
    if (!layout::HasMetadata(root)) {
        return false;
    }
    // フォルダー内のリンク先に偶然存在するマニフェストを根拠にしない。
    for (const auto& path : {root / L"Data", layout::Manifest(root), layout::Content(root),
                             root / L"Data/Binaries", layout::Binary(root)}) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return false;
        }
    }
    std::string text;
    if (!util::file_io::ReadText(layout::Manifest(root) / L"game.manifest.toml", text)) {
        return false;
    }
    const auto result = toml::parse(text);
    if (!result || result.table()["layout"].value_or(std::string{}) != "structured") {
        return false;
    }
    const auto product = result.table()["product_name"].value_or(std::string{});
    const auto entry = util::path_util::FromUtf8(product + ".exe");
    if (product.empty() || entry.has_parent_path() || product.find_first_of("\\/:") != std::string::npos) {
        return false;
    }
    std::error_code error;
    return std::filesystem::is_regular_file(root / entry, error)
        && std::filesystem::is_regular_file(layout::Binary(root) / L"GameRuntime.exe", error);
}

/// @note 出力先と重なってはいけないプロジェクトのデータディレクトリ。
constexpr const char* kProtectedDirs[] = {
    "Assets", "Library", "ProjectSettings", "Src", "Include", "Binaries", "Build",
};
} // namespace

std::vector<std::string> BuildSettings::EnabledScenes() const
{
    std::vector<std::string> result;
    for (const auto& scene : scenes)
        if (scene.enabled) {
            result.push_back(scene.path);
        }
    return result;
}

std::filesystem::path BuildSettings::ResolveOutputPath(const std::string& projectRoot) const
{
    // 絶対/相対パスどちらも受け付け、保存時は相対パスを優先する (別 PC へ移しても動くように)。
    std::filesystem::path out = util::path_util::FromUtf8(outputDirectory);
    if (out.is_absolute()) {
        return out;
    }
    return util::path_util::FromUtf8(projectRoot) / out;
}

std::filesystem::path BuildSettings::ResolveIconPath(const std::string& projectRoot) const
{
    if (iconPath.empty()) {
        return {};
    }
    std::filesystem::path icon = util::path_util::FromUtf8(iconPath);
    if (icon.is_absolute()) {
        return icon;
    }
    return util::path_util::FromUtf8(projectRoot) / icon;
}

bool BuildSettings::ValidateOutputPath(const std::string& projectRoot, std::string& outReason) const
{
    outReason.clear();

    if (packageLayout != "flat" && packageLayout != "structured") {
        outReason = "Package layout must be flat or structured.";
        return false;
    }
    if (util::StringUtils::Trim(outputDirectory).empty()) {
        outReason = "Output Directory is empty — it would resolve to the project root.";
        return false;
    }
    if (projectRoot.empty()) {
        outReason = "No project is open.";
        return false;
    }
    if (outputDirectory.find('\0') != std::string::npos || projectRoot.find('\0') != std::string::npos) {
        outReason = "Output Directory and project root must not contain NUL.";
        return false;
    }

    std::filesystem::path root;
    std::filesystem::path out;
    if (!CanonicalPath(util::path_util::FromUtf8(projectRoot), root, outReason)
        || !CanonicalPath(ResolveOutputPath(projectRoot), out, outReason)) {
        return false;
    }
    std::error_code error;
    const bool rootExists = std::filesystem::is_directory(root, error);
    if (error || !rootExists) {
        outReason = "Project root is not a readable directory.";
        return false;
    }

    if (!out.has_relative_path()) {
        outReason = "Output Directory is a drive root: "
                  + util::path_util::ToUtf8(out);
        return false;
    }
    if (ContainsOrEquals(out, root)) {
        outReason = "Output Directory contains the project itself ("
                  + util::path_util::ToUtf8(out) + ") — committing the build would delete it.";
        return false;
    }
    for (const char* name : kProtectedDirs) {
        std::filesystem::path dir;
        if (!CanonicalPath(root / name, dir, outReason)) {
            return false;
        }
        if (!ContainsOrEquals(dir, out) && !ContainsOrEquals(out, dir)) {
            continue;
        }
        outReason = std::string("Output Directory overlaps the project's ") + name + "/ folder.";
        return false;
    }

    // 既に中身があるフォルダは、前回の配布物 (game.manifest.toml を持つ) でない限り拒否する。
    // 検査できない既存フォルダーや通常ファイルは、削除対象として許可しない。
    const std::filesystem::file_status status = std::filesystem::status(out, error);
    if (error && error != std::errc::no_such_file_or_directory) {
        outReason = "Output Directory could not be inspected: " + error.message();
        return false;
    }
    if (status.type() == std::filesystem::file_type::not_found || error == std::errc::no_such_file_or_directory) {
        std::filesystem::path parent = out.parent_path();
        while (!parent.empty()) {
            error.clear();
            const std::filesystem::file_status parentStatus = std::filesystem::status(parent, error);
            if (error && error != std::errc::no_such_file_or_directory) {
                outReason = "Output parent could not be inspected: " + error.message();
                return false;
            }
            if (std::filesystem::exists(parentStatus)) {
                if (std::filesystem::is_directory(parentStatus)) {
                    return true;
                }
                outReason = "Output parent exists and is not a directory.";
                return false;
            }
            const std::filesystem::path next = parent.parent_path();
            if (next == parent) {
                break;
            }
            parent = next;
        }
        outReason = "Output Directory has no existing directory ancestor.";
        return false;
    }
    if (!std::filesystem::is_directory(status)) {
        outReason = "Output Directory exists and is not a directory.";
        return false;
    }
    error.clear();
    const bool isEmpty = std::filesystem::is_empty(out, error);
    if (error) {
        outReason = "Output Directory could not be enumerated: " + error.message();
        return false;
    }
    if (!isEmpty) {
        const bool previousBuild = std::filesystem::is_regular_file(out / "game.manifest.toml", error);
        if (error && error != std::errc::no_such_file_or_directory) {
            outReason = "Previous package manifest could not be inspected: " + error.message();
            return false;
        }
        // ランチャーが欠けた配布物でも、内部のマニフェストを従来形式の出力先と取り違えない。
        if (previousBuild && ContainsOrEquals(util::package_layout::Manifest(out.parent_path().parent_path()), out)) {
            outReason = "Select the package root, not its Data/Manifest directory.";
            return false;
        }
        if (!previousBuild && !IsStructuredPackage(out)) {
            outReason = "Output Directory is not empty and is not a previous build "
                        "(no game.manifest.toml): "
                      + util::path_util::ToUtf8(out)
                      + " — the build deletes it entirely. Pick an empty or dedicated folder.";
            return false;
        }
        // 従来版を遊んだフォルダーを開発側で丸ごと置換すると、初回の設定移行より前にデータが失われる。
        for (const auto* file : {L"Saves/save0.toml", L"Config/settings.toml"}) {
            if (std::filesystem::exists(out / file, error) || error) {
                outReason = "The existing package has local saves or settings. Choose a separate output directory.";
                return false;
            }
        }
    }

    return true;
}

} // namespace fbzz::editor
