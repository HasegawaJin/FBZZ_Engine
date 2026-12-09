/// @file    ImportCacheStore.cpp
/// @brief   Library/ImportCache.toml の読み書き。
/// @author  Hasegawa Jin
/// @date    2026-09-09
#include <Editor/Import/Settings/ImportCacheStore.hpp>

#include <Engine/Asset/AssetDatabase.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>

#include <toml++/toml.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

namespace fbzz::editor {
namespace {

/// std::map なので書き出しは常に guid 順で安定する。差分としても読める。
std::map<std::string, ImportCacheStore::Entry> s_importCacheEntries;
/// 読み込み済みプロジェクトの root。変わっていれば別プロジェクトなので読み直す。
std::string s_importCacheProjectRoot;
bool        s_importCacheLoaded = false;
std::mutex  s_importCacheMutex;

std::string ImportCacheFilePath(const std::string& projectRoot)
{
    return projectRoot + "Library/ImportCache.toml";
}

/// @brief 開いているプロジェクトが変わっていれば、インポートキャッシュを読み直す。
/// @return 現在のプロジェクト root。AssetDatabase 未初期化なら空文字列。
/// @pre s_importCacheMutex を取得済みであること。
std::string EnsureImportCacheLoaded()
{
    const std::string projectRoot = asset::AssetDatabase::ProjectRoot();
    if (projectRoot.empty()) {
        return {};
    }
    if (s_importCacheLoaded && projectRoot == s_importCacheProjectRoot) {
        return projectRoot;
    }

    s_importCacheEntries.clear();
    s_importCacheProjectRoot = projectRoot;
    s_importCacheLoaded      = true;

    const std::string path = ImportCacheFilePath(projectRoot);
    std::string text;
    if (!util::file_io::ReadText(path, text)) {
        return projectRoot;
    }

    std::istringstream iss(text);
    const auto parsed = toml::parse(iss);
    if (!parsed) {
        // 壊れていても復旧は要らない。空から作り直せば、次の走査で焼き直されるだけ。
        FBZZ_LOG_WARN("ImportCacheStore: parse failed, starting empty [%s]", path.c_str());
        return projectRoot;
    }

    const toml::table* hashes = parsed.table()["hashes"].as_table();
    if (!hashes) {
        return projectRoot;
    }
    for (const auto& [guid, value] : *hashes) {
        const toml::table* entry = value.as_table();
        if (!entry) {
            continue;
        }
        ImportCacheStore::Entry loaded;
        loaded.contentHash  = (*entry)["content"].value_or(std::string{});
        loaded.settingsHash = (*entry)["settings"].value_or(std::string{});
        // TOML の整数は int64_t。負値は «壊れた記録» なので目印を捨てる (0 = 未記録)。
        const int64_t rawSize = (*entry)["size"].value_or(int64_t{0});
        loaded.size  = rawSize > 0 ? static_cast<uint64_t>(rawSize) : 0;
        loaded.mtime = (*entry)["mtime"].value_or(int64_t{0});
        if (loaded.Empty()) {
            continue;
        }
        s_importCacheEntries.emplace(std::string(guid.str()), std::move(loaded));
    }
    return projectRoot;
}

/// @brief インポートキャッシュをファイルへ書く。
/// @param[in] projectRoot 書き込み先のプロジェクト root。
/// @return 書けたら true。
/// @pre s_importCacheMutex を取得済みであること。
bool WriteImportCacheFile(const std::string& projectRoot)
{
    std::ostringstream out;
    out << "# Auto-generated: rewritten every time an import succeeds. Manual edits are not read back.\n"
           "# Asset GUID -> fingerprint from the previous import. The generated output lives in\n"
           "# Library/Baked/<guid>/ and is re-baked when content / settings no longer match the current ones.\n"
           "#\n"
           "# content = hash of the source's contents. size / mtime are hints for saying\n"
           "#           'it has not changed' without reading the contents; they are not part of the decision.\n"
           "#           If either one moved, the contents are re-read and content makes the final call.\n"
           "#\n"
           "# WHY here and not in .meta: size / mtime differ per person, machine and clone.\n"
           "#     Writing them to the git-tracked .meta would leave everyone working on the same project with a permanent diff.\n\n";
    out << "count = " << s_importCacheEntries.size() << "\n\n[hashes]\n";
    // guid も hash も hex に限定済みなので、リテラル文字列でエスケープが要らない。
    for (const auto& [guid, entry] : s_importCacheEntries) {
        out << '\'' << guid << "' = { content = '" << entry.contentHash
            << "', settings = '" << entry.settingsHash
            << "', size = " << entry.size
            << ", mtime = " << entry.mtime << " }\n";
    }

    util::dir_util::EnsureDirectory(projectRoot + "Library");
    const std::string path = ImportCacheFilePath(projectRoot);
    if (util::file_io::WriteText(path, out.str())) {
        return true;
    }
    FBZZ_LOG_WARN("ImportCacheStore: write failed [%s]", path.c_str());
    return false;
}

/// @brief GUID が 32 桁の 16 進文字列か判定する。
/// @param[in] guid 判定する GUID。
/// @return 形式が正しければ true。
/// @note 引用符やセクション記号が混ざった GUID をそのまま書くと、ファイルごと壊れて、他の全アセットの fingerprint まで道連れになる。
bool IsWellFormedGuid(const std::string& guid)
{
    return guid.size() == 32 && std::all_of(guid.begin(), guid.end(),
                                    [](unsigned char c) { return std::isxdigit(c) != 0; });
}

} // namespace

ImportCacheStore::Entry ImportCacheStore::Load(const std::string& assetGuid)
{
    if (assetGuid.empty()) {
        return {};
    }

    std::lock_guard lock(s_importCacheMutex);
    if (EnsureImportCacheLoaded().empty()) {
        return {};
    }

    const auto it = s_importCacheEntries.find(assetGuid);
    return it != s_importCacheEntries.end() ? it->second : Entry{};
}

bool ImportCacheStore::Save(const std::string& assetGuid, const Entry& entry)
{
    if (entry.Empty() || !IsWellFormedGuid(assetGuid)) {
        return false;
    }

    std::lock_guard lock(s_importCacheMutex);
    const std::string projectRoot = EnsureImportCacheLoaded();
    if (projectRoot.empty()) {
        return false;
    }

    const auto it = s_importCacheEntries.find(assetGuid);
    if (it != s_importCacheEntries.end()
        && it->second.contentHash  == entry.contentHash
        && it->second.settingsHash == entry.settingsHash
        && it->second.size         == entry.size
        && it->second.mtime        == entry.mtime) {
        return true;
    }

    s_importCacheEntries[assetGuid] = entry;
    return WriteImportCacheFile(projectRoot);
}

bool ImportCacheStore::RefreshStamp(const std::string& assetGuid, uint64_t size, int64_t mtime)
{
    if (!IsWellFormedGuid(assetGuid)) {
        return false;
    }

    std::lock_guard lock(s_importCacheMutex);
    const std::string projectRoot = EnsureImportCacheLoaded();
    if (projectRoot.empty()) {
        return false;
    }

    const auto it = s_importCacheEntries.find(assetGuid);
    if (it == s_importCacheEntries.end()) {
        return false;
    }
    if (it->second.size == size && it->second.mtime == mtime) {
        return true;
    }

    it->second.size  = size;
    it->second.mtime = mtime;
    return WriteImportCacheFile(projectRoot);
}

size_t ImportCacheStore::Forget(const std::vector<std::string>& guids)
{
    if (guids.empty()) {
        return 0;
    }

    std::lock_guard lock(s_importCacheMutex);
    const std::string projectRoot = EnsureImportCacheLoaded();
    if (projectRoot.empty()) {
        return 0;
    }

    size_t dropped = 0;
    for (const std::string& guid : guids) {
        dropped += s_importCacheEntries.erase(guid);
    }

    if (dropped > 0) {
        WriteImportCacheFile(projectRoot);
    }
    return dropped;
}

bool ImportCacheStore::Rekey(const std::string& oldGuid, const std::string& newGuid)
{
    if (!IsWellFormedGuid(oldGuid) || !IsWellFormedGuid(newGuid)) {
        return false;
    }
    if (oldGuid == newGuid) {
        return true;
    }

    std::lock_guard lock(s_importCacheMutex);
    const std::string projectRoot = EnsureImportCacheLoaded();
    if (projectRoot.empty()) {
        return false;
    }

    const auto it = s_importCacheEntries.find(oldGuid);
    // 未記録なら移すものが無い
    if (it == s_importCacheEntries.end()) {
        return true;
    }

    s_importCacheEntries[newGuid] = it->second;
    s_importCacheEntries.erase(it);
    return WriteImportCacheFile(projectRoot);
}

} // namespace fbzz::editor
