/// @file    ProjectDocumentMigration.cpp
/// @brief   プロジェクトの Assets 配下の旧形式の文書 (.scene / .prefab / .vfx) を現行形式へ一括で書き換える。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Engine/Scene/Serialization/ProjectDocumentMigration.hpp>

#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Scene/Serialization/SceneDocumentMigration.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <cctype>
#include <optional>
#include <sstream>
#include <system_error>
#include <utility>

namespace fbzz::scene {
namespace {

/// @brief 拡張子から文書の種類を決める。対象外なら nullopt。
std::optional<SceneDocumentKind> KindOf(const std::filesystem::path& path)
{
    std::string extension = util::path_util::ToUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".scene") {
        return SceneDocumentKind::Scene;
    }
    if (extension == ".prefab" || extension == ".vfx") {
        return SceneDocumentKind::Fragment;
    }
    return std::nullopt;
}

/// @brief 1 文書を調べ、旧形式なら (apply のとき) 書き直す。現行形式なら entry を返さない。
std::optional<DocumentMigrationEntry> MigrateOne(const std::filesystem::path& file,
                                                 SceneDocumentKind kind, bool apply)
{
    DocumentMigrationEntry entry;
    entry.path = util::path_util::ToUtf8(file);

    std::string text;
    if (!util::file_io::ReadText(file, text)) {
        entry.error = "読み込めません";
        return entry;
    }
    toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
        entry.error = "TOML として読めません: " + std::string(parsed.error().description());
        return entry;
    }
    toml::table& document = parsed.table();
    if (!SceneDocumentNeedsMigration(document, kind)) {
        return std::nullopt;
    }
    if (!apply) {
        return entry;
    }

    MigrateSceneDocument(document, kind);
    if (SceneDocumentNeedsMigration(document, kind)) {
        entry.error = "移行後も旧形式のキーが残るため書き込みません";
        return entry;
    }
    std::ostringstream stream;
    stream << document;
    const std::string migrated = stream.str();
    // 書く前に読み直す。壊れた文書を保存してしまうと元へ戻せない。
    if (!toml::parse(migrated)) {
        entry.error = "移行結果が TOML として読めないため書き込みません";
        return entry;
    }
    if (!util::file_io::WriteTextAtomic(entry.path, migrated)) {
        entry.error = "書き込めません";
        return entry;
    }
    entry.rewritten = true;
    return entry;
}

} // namespace

ProjectMigrationReport MigrateProjectDocuments(const std::filesystem::path& projectRoot, bool apply)
{
    ProjectMigrationReport report;
    std::error_code error;
    const std::filesystem::path assets = asset::ProjectAssetsDirPath(projectRoot);
    std::filesystem::recursive_directory_iterator it(assets, std::filesystem::directory_options::skip_permission_denied, error);
    if (error) {
        return report;
    }
    for (const std::filesystem::recursive_directory_iterator end; it != end; it.increment(error)) {
        if (error) {
            break;
        }
        if (!it->is_regular_file(error)) {
            continue;
        }
        const auto kind = KindOf(it->path());
        if (!kind) {
            continue;
        }
        ++report.scanned;
        auto entry = MigrateOne(it->path(), *kind, apply);
        if (!entry) {
            continue;
        }
        ++report.needed;
        if (!entry->error.empty()) {
            ++report.failed;
            FBZZ_LOG_ERROR("ProjectMigration: %s: %s", entry->path.c_str(), entry->error.c_str());
        } else if (entry->rewritten) {
            ++report.rewritten;
        }
        // 相対パスへ直す。絶対パスを返すと結果が他のマシンで読めない。
        std::error_code relativeError;
        const std::filesystem::path relative = std::filesystem::relative(it->path(), projectRoot, relativeError);
        if (!relativeError) {
            entry->path = util::path_util::ToUtf8(relative);
            std::replace(entry->path.begin(), entry->path.end(), '\\', '/');
        }
        report.entries.push_back(std::move(*entry));
    }
    return report;
}

} // namespace fbzz::scene
