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
/// @note スレッド: このストアは、メインスレッド (UI・Operator) と TaskSystem のワーカー (インポート完了時の Save など) の両方から呼ばれうる。
/// @note s_importCacheEntries・s_importCacheProjectRoot・s_importCacheLoaded は、3 つとも s_importCacheMutex の下でだけ読み書きする。1 つでもロック無しで触ると、読み込みの途中の状態 (Loaded だが Entries は空など) が見えてしまう。
/// @note 用語: データ競合とは、2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込みである状態で、C++ では未定義動作になる。
std::map<std::string, ImportCacheStore::Entry> s_importCacheEntries;
/// 読み込み済みプロジェクトの root。変わっていれば別プロジェクトなので読み直す。
std::string s_importCacheProjectRoot;
bool        s_importCacheLoaded = false;
/// @note s_importCacheMutex は上の 3 つを守る。公開関数 (Load/Save/RefreshStamp/Forget/Rekey) は入口で必ず取り、内部関数 (Ensure/Write) は「取得済み」を前提にして自分では取らない (再入すると自分自身で待ってデッドロックするため)。
/// @note ロックは 1 本だけで、保持したまま他のロックを取らない。ただしロックの中でファイル I/O (WriteImportCacheFile) を行うので、書き込み中は他スレッドの呼び出しが待たされる。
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
    // EnsureImportCacheLoaded: 公開関数の入口 (ロック取得後) から呼ばれ、開いているプロジェクトのキャッシュがメモリに載っているかを確かめ、無ければファイルから読む。
    // プロジェクトが切り替わっていたら (root が違う)、前のプロジェクトのエントリーを捨てて読み直す。ロックの中で行うので、読み込み途中の状態は他スレッドから見えない。
    const std::string projectRoot = asset::AssetDatabase::ProjectRoot();
    if (projectRoot.empty()) {
        return {};
    }
    if (s_importCacheLoaded && projectRoot == s_importCacheProjectRoot) {
        return projectRoot;
    }

    // 先に Loaded を立ててから読む。読み込みに失敗しても、次の呼び出しで何度も読み直さないため (壊れていれば空から始める)。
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
    // WriteImportCacheFile: メモリ上の全エントリーを 1 つのファイルとして書き出す。ロック取得後に呼ばれ、書いている間 s_importCacheEntries は他スレッドから変更されない。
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
    // Load: 任意のスレッドから呼べる。ロックの中でコピーを返すので、呼び出し元は返った Entry を、ロック無しで安全に使える (参照を返すと、他スレッドの更新で壊れる)。
    if (assetGuid.empty()) {
        return {};
    }

    // キャッシュ全体を 1 本のロックで守る。lock_guard は、関数を抜けるとき (return・例外) に必ず自動で解除する。
    std::lock_guard lock(s_importCacheMutex);
    if (EnsureImportCacheLoaded().empty()) {
        return {};
    }

    const auto it = s_importCacheEntries.find(assetGuid);
    return it != s_importCacheEntries.end() ? it->second : Entry{};
}

bool ImportCacheStore::Save(const std::string& assetGuid, const Entry& entry)
{
    // Save: インポート完了時に、ワーカーとメインのどちらからも呼ばれうる。
    // 読んでから書くまで (同じ内容か確かめる → 書く) を同じロックの中で行う。間に別スレッドが割り込むと、同じ GUID の更新が失われるため。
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
        // 同じ内容なら書き込みを省く。ファイル I/O をロックの中でしているので、無駄な書き込みを減らすと、他スレッドの待ちも減る。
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
    // RefreshStamp: 内容は変わらず size/mtime だけ変わったときの更新。検索 → 更新 → 書き出しを 1 つのロックの中で行う。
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
    // Forget: 複数の GUID をまとめて消す。1 回のロックで全部消してから 1 回だけ書き出し、書き出し回数と待ち時間を抑える。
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
    // Rekey: GUID の付け替え。「新しいキーへコピー → 古いキーを削除 → 書き出し」を 1 つのロックの中で行う。途中で別スレッドが見ると、同じ記録が 2 つ (または 0 個) に見えてしまうため。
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
