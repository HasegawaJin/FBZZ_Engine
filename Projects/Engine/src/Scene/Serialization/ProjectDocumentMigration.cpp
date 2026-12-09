/// @file    ProjectDocumentMigration.cpp
/// @brief   プロジェクトの Assets 配下の旧形式の文書 (.scene / .prefab / .vfx / .terrain / .mat / .meta / .animctrl) を現行形式へ一括で書き換える。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Engine/Scene/Serialization/ProjectDocumentMigration.hpp>

#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Asset/References/AssetMetaMigration.hpp>
#include <Engine/Asset/Material/MaterialDocumentMigration.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Terrain/FzTerrainMigration.hpp>
#include <Engine/Scene/Serialization/SceneDocumentMigration.hpp>
#include <Engine/Scene/Terrain/TerrainDocumentMigration.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::scene {
namespace {

/// @brief 書き直す文書の形式。形式ごとに旧形式の判定と移行の関数が違う。
enum class DocumentFormat {
    Scene,     ///< .scene
    Prefab,    ///< .prefab
    Fragment,  ///< .vfx
    Terrain,   ///< .terrain (TOML)
    Material,  ///< .mat
    AssetMeta, ///< .meta
};

/// @brief 旧コントローラーの拡張子。中身は .animcontroller と同じ TOML で、拡張子だけが違う。
constexpr const char* kOldControllerExtension = ".animctrl";
constexpr const char* kControllerExtension = ".animcontroller";

std::string LowerExtension(const std::filesystem::path& path)
{
    std::string extension = util::path_util::ToUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

/// @brief 拡張子から文書の形式を決める。対象外なら nullopt。
std::optional<DocumentFormat> FormatOf(const std::filesystem::path& path)
{
    const std::string extension = LowerExtension(path);
    if (extension == ".scene") {
        return DocumentFormat::Scene;
    }
    if (extension == ".prefab") {
        return DocumentFormat::Prefab;
    }
    if (extension == ".vfx") {
        return DocumentFormat::Fragment;
    }
    if (extension == ".terrain") {
        return DocumentFormat::Terrain;
    }
    if (extension == ".mat") {
        return DocumentFormat::Material;
    }
    if (extension == asset::META_EXTENSION) {
        return DocumentFormat::AssetMeta;
    }
    return std::nullopt;
}

bool NeedsMigration(const toml::table& document, DocumentFormat format)
{
    switch (format) {
    case DocumentFormat::Scene:
        return SceneDocumentNeedsMigration(document, SceneDocumentKind::Scene);
    case DocumentFormat::Prefab:
        return SceneDocumentNeedsMigration(document, SceneDocumentKind::Prefab);
    case DocumentFormat::Fragment:
        return SceneDocumentNeedsMigration(document, SceneDocumentKind::Fragment);
    case DocumentFormat::Terrain:
        return TerrainDocumentNeedsMigration(document);
    case DocumentFormat::Material:
        return asset::MaterialDocumentNeedsMigration(document);
    case DocumentFormat::AssetMeta:
        return asset::AssetMetaNeedsMigration(document);
    }
    return false;
}

void Migrate(toml::table& document, DocumentFormat format)
{
    switch (format) {
    case DocumentFormat::Scene:
        (void)MigrateSceneDocument(document, SceneDocumentKind::Scene);
        break;
    case DocumentFormat::Prefab:
        (void)MigrateSceneDocument(document, SceneDocumentKind::Prefab);
        break;
    case DocumentFormat::Fragment:
        (void)MigrateSceneDocument(document, SceneDocumentKind::Fragment);
        break;
    case DocumentFormat::Terrain:
        (void)MigrateTerrainDocument(document);
        break;
    case DocumentFormat::Material:
        (void)asset::MigrateMaterialDocument(document);
        break;
    case DocumentFormat::AssetMeta:
        (void)asset::MigrateAssetMeta(document);
        break;
    }
}

/// @brief 1 文書を調べ、旧形式なら (apply のとき) 書き直す。現行形式なら entry を返さない。
std::optional<DocumentMigrationEntry> MigrateOne(const std::filesystem::path& file,
                                                 DocumentFormat format, bool apply)
{
    DocumentMigrationEntry entry;
    entry.path = util::path_util::ToUtf8(file);

    std::string text;
    if (!util::file_io::ReadText(file, text)) {
        entry.error = "Cannot read the file.";
        return entry;
    }
    // .meta と .mat は数が多い。旧形式の目印の語を含まないものは TOML として読むまでもない。
    if (format == DocumentFormat::AssetMeta && text.find("cache") == std::string::npos) {
        return std::nullopt;
    }
    if (format == DocumentFormat::Material && text.find("grassShading") == std::string::npos) {
        return std::nullopt;
    }
    toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
        entry.error = "Cannot parse as TOML: " + std::string(parsed.error().description());
        return entry;
    }
    toml::table& document = parsed.table();
    if (!NeedsMigration(document, format)) {
        return std::nullopt;
    }
    if (!apply) {
        return entry;
    }

    Migrate(document, format);
    if (NeedsMigration(document, format)) {
        entry.error = "Not written because legacy keys remain after migration.";
        return entry;
    }
    std::ostringstream stream;
    stream << document;
    const std::string migrated = stream.str();
    // 書く前に読み直す。壊れた文書を保存してしまうと元へ戻せない。
    if (!toml::parse(migrated)) {
        entry.error = "Not written because the migrated result cannot be parsed as TOML.";
        return entry;
    }
    if (!util::file_io::WriteTextAtomic(entry.path, migrated)) {
        entry.error = "Cannot write the file.";
        return entry;
    }
    entry.rewritten = true;
    return entry;
}

/// @brief .terrain がバイナリ (FZTN) か。TOML の .terrain と拡張子が同じなので、先頭 4 バイトで見分ける。
bool IsBinaryTerrainFile(const std::filesystem::path& file)
{
    std::ifstream stream(file, std::ios::binary);
    char magic[4]{};
    stream.read(magic, sizeof(magic));
    return stream.gcount() == 4 && magic[0] == 'F' && magic[1] == 'Z' && magic[2] == 'T' && magic[3] == 'N';
}

/// @brief バイナリの .terrain (FZTN) を調べ、旧版 (v1) なら (apply のとき) 現行版で書き直す。現行版なら entry を返さない。
std::optional<DocumentMigrationEntry> MigrateBinaryTerrain(const std::filesystem::path& file, bool apply)
{
    DocumentMigrationEntry entry;
    entry.path = util::path_util::ToUtf8(file);

    std::vector<std::uint8_t> bytes;
    if (!util::file_io::ReadBinary(file, bytes)) {
        entry.error = "Cannot read the file.";
        return entry;
    }
    if (!asset::FzTerrainNeedsMigration(bytes)) {
        return std::nullopt;
    }
    if (!apply) {
        return entry;
    }

    std::vector<std::uint8_t> migrated;
    if (!asset::MigrateFzTerrain(bytes, migrated)) {
        entry.error = "Not written because the data cannot be fully read as FZTN v1.";
        return entry;
    }
    if (asset::FzTerrainNeedsMigration(migrated) || !asset::IsFzTerrainBinary(migrated)) {
        entry.error = "Not written because the data is still the old version after migration.";
        return entry;
    }
    if (!util::file_io::WriteBinaryAtomic(file, migrated.data(), migrated.size())) {
        entry.error = "Cannot write the file.";
        return entry;
    }
    entry.rewritten = true;
    return entry;
}

/// @brief 旧拡張子 (.animctrl) のコントローラーを .animcontroller へ改名する。.meta (GUID) も一緒に移す。
/// @note 形式は同じなので中身は変えない。GUID が変わらないので、GUID で参照する文書は書き換えずに済む。
DocumentMigrationEntry MigrateOldController(const std::filesystem::path& file, bool apply)
{
    DocumentMigrationEntry entry;
    entry.path = util::path_util::ToUtf8(file);
    if (!apply) {
        return entry;
    }

    std::filesystem::path target = file;
    target.replace_extension(kControllerExtension);
    const std::filesystem::path sidecar = asset::MetaSidecarFsPath(file);
    const std::filesystem::path targetSidecar = asset::MetaSidecarFsPath(target);
    if (util::file_io::Exists(target) || util::file_io::Exists(targetSidecar)) {
        entry.error = "Not renamed because the destination (.animcontroller) already exists.";
        return entry;
    }
    if (!util::file_io::Rename(file, target)) {
        entry.error = "Cannot rename the file.";
        return entry;
    }
    if (util::file_io::Exists(sidecar) && !util::file_io::Rename(sidecar, targetSidecar)) {
        // GUID を失わないよう、本体も元へ戻す。
        (void)util::file_io::Rename(target, file);
        entry.error = "Reverted because the .meta file cannot be renamed.";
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
        std::optional<DocumentMigrationEntry> entry;
        if (LowerExtension(it->path()) == kOldControllerExtension) {
            entry = MigrateOldController(it->path(), apply);
        } else if (const auto format = FormatOf(it->path())) {
            entry = *format == DocumentFormat::Terrain && IsBinaryTerrainFile(it->path())
                ? MigrateBinaryTerrain(it->path(), apply)
                : MigrateOne(it->path(), *format, apply);
        } else {
            continue;
        }
        ++report.scanned;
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
