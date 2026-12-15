/// @file    AssetDatabase.cpp
/// @brief   GUID ⇄ アセットパスの双方向インデックス実装。
/// @author  Hasegawa Jin
/// @date    2026-07-08
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include "AssetDatabaseState.hpp"
#include <Engine/Asset/Registry/MetaFile.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PackageUserData.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <mutex>
#include <random>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::asset {

namespace detail {

AssetDatabaseState& GetAssetDatabaseState() noexcept
{
    static AssetDatabaseState state;
    return state;
}

uint64_t DirectMeshPathRevision()
{
    auto& state = GetAssetDatabaseState();
    std::lock_guard lock(state.mutex);
    return state.revision - state.unrelatedInsertions;
}

} // namespace detail

namespace {

/// @brief ルートを決め直した回数。ProjectRootVersion が錠なしで返す。書くのは ResetIndexLocked (索引の錠の中) だけ。
std::atomic<uint64_t> g_projectRootVersion{0};

/// @brief 全状態への短縮入口。状態の実体と各フィールドの意味は AssetDatabaseState.hpp にある。
inline detail::AssetDatabaseState& Db() noexcept
{
    return detail::GetAssetDatabaseState();
}

/// @pre 呼び出し側が 状態の mutex を保持していること。
void SetMappingLocked(std::unordered_map<std::string, std::string>& index,
                       const std::string& key, const std::string& value, bool overwrite = true)
{
    // 新しい対応を追加した場合だけ索引の版を進める。
    const auto [entry, inserted] = index.try_emplace(key, value);
    if (inserted) {
        ++Db().revision;
        // LibraryBakedPath はモデル原本の GUID から生成先を引く。双方向の索引のどちらに
        // 原本が現れても無効化し、移動・削除・上書き・リセットもすべて通常の版の進行に従う。
        if (!IsModelSourcePath(key) && !IsModelSourcePath(value)) {
            ++Db().unrelatedInsertions;
        }
        return;
    }

    // 既存の対応は、上書きを許可した呼び出しで値が変わるときだけ更新する。
    if (!overwrite || entry->second == value) {
        return;
    }
    entry->second = value;
    ++Db().revision;
}

/// @pre 呼び出し側が 状態の mutex を保持していること。
void EraseMappingLocked(std::unordered_map<std::string, std::string>& index,
                         const std::string& key)
{
    if (index.erase(key) != 0) {
        ++Db().revision;
    }
}

/// @pre 呼び出し側が 状態の mutex を保持していること。
void ClearSharedMappingsLocked()
{
    if (!Db().sharedGuidToPath.empty() || !Db().sharedPathToGuid.empty() || !Db().ambiguousSharedGuids.empty()) {
        ++Db().revision;
    }
    Db().sharedGuidToPath.clear();
    Db().sharedPathToGuid.clear();
    Db().ambiguousSharedGuids.clear();
}

std::string NormalizePath(std::string path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

/// @note パス索引キー。Windows はパス大文字小文字非区別のため小文字化して同一視する。
std::string PathKey(const std::string& absPath)
{
    return util::StringUtils::ToLowerCopy(NormalizePath(absPath));
}

/// @note `<asset>.meta` から guid を読む。無ければ空文字列。
std::string ReadGuidFromMeta(const std::string& metaPath)
{
    std::string text;
    if (!util::file_io::ReadText(metaPath, text)) {
        return {};
    }

    // パース成功後に guid を取得し、索引のキーと同じ小文字表現へ揃える。
    std::istringstream metaStream(text);
    const auto parsed = toml::parse(metaStream);
    if (!parsed) {
        return {};
    }
    const auto guid = parsed.table()["meta"]["guid"].value<std::string>();
    if (!guid) {
        return {};
    }
    return util::StringUtils::ToLowerCopy(*guid);
}

/// @note .meta に [meta] guid を書き込む。既存の他セクション ([texture] 等) は保持する。
bool WriteGuidToMeta(const std::string& metaPath, const std::string& guid)
{
    toml::table root;
    std::string existing;
    if (util::file_io::ReadText(metaPath, existing)) {
        std::istringstream iss(existing);
        const auto parsed = toml::parse(iss);
        if (parsed) {
            root = parsed.table();
        }
    }

    auto* meta = root["meta"].as_table();
    if (!meta) {
        toml::table metaTbl;
        metaTbl.insert("guid", guid);
        root.insert("meta", std::move(metaTbl));
    } else {
        meta->insert_or_assign("guid", guid);
    }

    std::ostringstream ss;
    ss << root;
    return MetaFile::Save(metaPath, ss.str());
}

/// @brief .meta から GUID を読み、無ければ新しい GUID を割り当てて書く。同じ .meta を同時に処理するスレッドがいても GUID は 1 つに決まる。
/// @param[in] metaPath `<asset>.meta` のパス。
/// @return 確定した GUID (小文字)。.meta を書けなかったときは空文字列。
/// @note 呼ばれるスレッド: 任意 (インポートのワーカー・メインスレッド)。呼び出し側は Db().mutex を持っていてはいけない (このロックの中でファイル入出力をするため)。
std::string EnsureGuidInMeta(const std::string& metaPath)
{
    // 1 回目の読み込みはロックを取らない。.meta が既にある通常の経路 (ほぼ全ての呼び出し) は、スレッド同士が待ち合わずに並列で読める。
    std::string guid = ReadGuidFromMeta(metaPath);
    if (!guid.empty()) {
        return guid;
    }
    // 配布物での遅延参照は既存の GUID だけを使い、インストール先には書き込まない。
    if (!util::package_user_data::Root().empty()) {
        return {};
    }

    // ここから先は「.meta に GUID が無い」場合だけ。「読んで無ければ書く」は 2 つの手順に分かれていて、間に別スレッドが割り込めると、
    // 2 つのスレッドが両方「無い」と判断し、それぞれ別の GUID を作って書き合う (後から書いたほうが勝ち、先に返した GUID は .meta に残らず参照が切れる)。
    // これを TOCTOU (Time Of Check To Time Of Use: 確認した時点と使う時点の間に状況が変わる競合) という。
    // そこで「読み直す → 作る → 書く」を 1 本のミューテックスの中で行い、同時に割り当てようとするスレッドを順番に通す。
    // 後から入ったスレッドは、ロックの中の読み直しで先のスレッドが書いた GUID を見つけてそれを返すので、GUID は 1 つに決まる。
    // 範囲を割り当ての部分だけにしているのは、.meta が無いアセットが一度に大量に来る場合を除けば、このロックを取る呼び出しが稀だから。
    // 取る順序: このロックの中で取るのは GenerateGuid の genMutex だけ (葉のロック)。Db().mutex は取らない。逆向きに取る箇所も無いのでデッドロックしない。
    static std::mutex s_metaAssignMutex;
    std::lock_guard lock(s_metaAssignMutex);
    guid = ReadGuidFromMeta(metaPath);
    if (!guid.empty()) {
        return guid;
    }
    guid = AssetDatabase::GenerateGuid();
    if (!WriteGuidToMeta(metaPath, guid)) {
        FBZZ_LOG_WARN("AssetDatabase: cannot write meta [%s]", metaPath.c_str());
        return {};
    }
    return guid;
}

/// @brief `Foo.fbx` のインポートで生成される従属フォルダ `Foo/` か判定する。
/// @note 従属フォルダは原本モデルから再生成されるため独立した guid を持たせない。持たせると
/// @note 再インポートのたびに孤児 .meta が残り索引が汚れる。
bool IsGeneratedModelPackageDir(const std::filesystem::path& dir)
{
    namespace fs = std::filesystem;
    const std::string stem = util::path_util::ToUtf8(dir.filename());
    if (stem.empty()) {
        return false;
    }

    // 兄弟に同名のモデル原本があれば、このフォルダはその出力先。
    static constexpr const char* kModelExts[] = { ".fbx", ".obj", ".gltf", ".glb" };
    for (const char* ext : kModelExts) {
        if (util::file_io::Exists(dir.parent_path() / (stem + ext))) {
            return true;
        }
    }
    // 原本が消えていても、内部コンテナが残っていれば生成物と分かる。
    std::error_code ec;
    return fs::exists(dir / (stem + FZASSET_EXTENSION), ec);
}

/// @brief 本体が存在しない孤児 .meta か。索引には載せず、削除もしない。
/// @note 大容量バイナリ (png/fbx/wav) を .gitignore しつつ .meta だけ追跡するリポジトリでは
/// @note clone 直後に本体不在の .meta が孤児として見える。ここで消すと guid 参照が一斉に切れ、
/// @note 入れ直しても新しい乱数 guid になり二度と戻らない。残せば本体が戻った時点で同じ
/// @note guid のまま復帰する (エディター内の削除は本体と対で移すため、ここへ来るのは
/// @note git / エクスプローラーで消された場合だけ)。代償として、同じパスへ別のアセットを
/// @note 作り直すと残った guid を引き継ぐ (ファイル入れ替えなら望ましい挙動として受け入れる)。
bool IsOrphanMeta(const std::filesystem::path& metaPath)
{
    const std::string metaUtf8 = util::path_util::ToUtf8(metaPath);
    // "Foo.png.meta" → "Foo.png" / "Textures.meta" → "Textures" (ディレクトリ)
    return !util::file_io::Exists(metaUtf8.substr(0, metaUtf8.size() - 5));
}

/// @brief ロック取得済み前提。同じ (guid, 弾かれたパス) を二重に積まない。
/// @note 索引の再構築や watcher の再通知で同じ衝突が何度も通る。件数がそのたびに
/// @note 増えると、通知バーの「N 件」が実際の重複数と合わなくなる。
void RecordConflictLocked(const std::string& guid, const std::string& keptPath,
                          const std::string& duplicatePath)
{
    const std::string dupKey = PathKey(duplicatePath);
    for (const AssetDatabase::GuidConflict& c : Db().conflicts) {
        if (c.guid == guid && PathKey(c.duplicatePath) == dupKey) {
            return;
        }
    }
    Db().conflicts.push_back({ guid, NormalizePath(keptPath), NormalizePath(duplicatePath) });
}

/// @brief `…/Assets/` 以降を返す。含まなければ空。
/// @note 索引には絶対パスが載るが、参照解決は `Assets/Models/Foo.fbx` のような論理パスの
/// @note まま入ってくることがあるため、先頭の `Assets/` も見る。区切りだけを探すと、
/// @note 先頭に来た `Assets/` を取りこぼして «別物» と判定する。
std::string RelativeToAnyAssetsRoot(const std::string& absPath)
{
    static constexpr std::string_view kLeading = "assets/";
    static constexpr std::string_view kEmbedded = "/assets/";

    const std::string lower = util::StringUtils::ToLowerCopy(NormalizePath(absPath));
    if (lower.rfind(kLeading, 0) == 0) {
        return lower.substr(kLeading.size());
    }
    const size_t pos = lower.rfind(kEmbedded);
    if (pos == std::string::npos) {
        return {};
    }
    return lower.substr(pos + kEmbedded.size());
}

/// @brief 同じ guid を名乗る 2 つのパスが、同じアセットの «コピー» か。
/// @note エンジンは共通シェーダーをプロジェクトの Assets へ配る。コピーは .meta ごと複製
/// @note されるので guid も同一になるが、これは «同じアセットが 2 箇所にある» のであって
/// @note 参照が別物へ吸われる本物の衝突ではない。区別せずに重複として鳴らすと、起動の
/// @note たびにエラーが出るうえ «直す» と guid が振り直されてどちらかの参照が本当に壊れる。
bool IsSameAssetCopyLocked(const std::string& firstPath, const std::string& secondPath)
{
    const std::string firstAssetRelativePath = RelativeToAnyAssetsRoot(firstPath);
    if (firstAssetRelativePath.empty()) {
        return false;
    }
    return firstAssetRelativePath == RelativeToAnyAssetsRoot(secondPath);
}

/// @note absPath が «開いているプロジェクトの» Assets 配下か。
bool IsUnderProjectAssetsLocked(const std::string& absPath)
{
    if (Db().assetsRoot.empty()) {
        return false;
    }
    const std::string key = PathKey(absPath);
    return key.rfind(util::StringUtils::ToLowerCopy(Db().assetsRoot), 0) == 0;
}

/// @brief 共有 Engine Assets 配下か。
/// @pre 呼び出し側がロックを保持していること。
bool IsUnderSharedAssetsLocked(const std::string& absPath)
{
    if (Db().sharedAssetsRoot.empty()) {
        return false;
    }
    std::error_code error;
    const auto path = util::path_util::FromUtf8(absPath);
    const auto canonical = std::filesystem::weakly_canonical(path, error);
    const std::string key = PathKey(util::path_util::ToUtf8(
        error ? path.lexically_normal() : canonical));
    const std::string root = util::StringUtils::ToLowerCopy(Db().sharedAssetsRoot);
    return key == root.substr(0, root.size() - 1) || key.rfind(root, 0) == 0;
}

/// @brief 読み取り専用の共有索引へ登録する。
/// @note 異なる実体が同じ GUID を名乗る場合は解決を拒否する。
void RegisterSharedLocked(const std::string& guid, const std::string& absPath)
{
    const std::string key = PathKey(absPath);
    if (Db().ambiguousSharedGuids.contains(guid)) {
        return;
    }

    if (const auto project = Db().guidToPath.find(guid); project != Db().guidToPath.end()) {
        const std::string projectKey = PathKey(project->second);
        std::error_code equivalentError;
        const bool sameFile = std::filesystem::equivalent(
            util::path_util::FromUtf8(project->second),
            util::path_util::FromUtf8(absPath), equivalentError) && !equivalentError;
        if (projectKey == key || sameFile
            || IsSameAssetCopyLocked(project->second, absPath)) {
            SetMappingLocked(Db().sharedPathToGuid, key, guid, false);
            return;
        }

        FBZZ_LOG_ERROR("AssetDatabase: duplicate guid [%s]\n  kept: %s\n  dup : %s",
                       guid.c_str(), project->second.c_str(), absPath.c_str());
        RecordConflictLocked(guid, project->second, absPath);
        SetMappingLocked(Db().sharedPathToGuid, key, guid, false);
        return;
    }

    const auto it = Db().sharedGuidToPath.find(guid);
    if (it != Db().sharedGuidToPath.end() && PathKey(it->second) != key) {
        if (std::error_code error; std::filesystem::equivalent(
                util::path_util::FromUtf8(it->second),
                util::path_util::FromUtf8(absPath), error) && !error) {
            SetMappingLocked(Db().sharedPathToGuid, key, guid, false);
            return;
        }

        Db().sharedGuidToPath.erase(it);
        ++Db().revision;
        if (Db().ambiguousSharedGuids.insert(guid).second) {
            ++Db().revision;
        }
        EraseMappingLocked(Db().sharedPathToGuid, PathKey(absPath));
        FBZZ_LOG_ERROR("AssetDatabase: ambiguous shared Engine guid [%s]", guid.c_str());
        return;
    }

    SetMappingLocked(Db().sharedGuidToPath, guid, NormalizePath(absPath), false);
    SetMappingLocked(Db().sharedPathToGuid, key, guid, false);
}

/// @brief ロック取得済み前提でインデックスに登録する。guid 重複はエラーログを出し先勝ち。
/// @note 1 つの実体は 1 つの GUID を持つ。.meta を持つ原本は .meta の guid、焼き込み生成物は原本の guid から
/// @note DeriveGuid で導いた guid (どちらも現行の識別方式で、一方が他方の旧形式ではない)。
void RegisterLocked(const std::string& guid, const std::string& absPath)
{
    const std::string key = PathKey(absPath);
    EraseMappingLocked(Db().movedPathAliases, key);
    Db().indexDirty = true;
    const auto it = Db().guidToPath.find(guid);
    if (it != Db().guidToPath.end() && PathKey(it->second) != key) {
        // 外部ツールの移動で Renamed 通知が欠落した場合、古い実体が消えていれば
        // 新しいパスを同じアセットとして受け入れる。両方が存在する場合は本当の
        // GUID 重複なので、先勝ちを維持して誤った参照の乗っ取りを防ぐ。
        if (!util::file_io::Exists(it->second)) {
            EraseMappingLocked(Db().pathToGuid, PathKey(it->second));
            SetMappingLocked(Db().guidToPath, guid, NormalizePath(absPath));
            SetMappingLocked(Db().pathToGuid, key, guid);
            return;
        }
        // 同じ実体を 2 通りのパス表記で登録しただけなら、そもそも衝突ではない。相対と
        // 絶対、ドライブ文字や中間ディレクトリの大文字小文字、ジャンクション経由 —
        // どれも «違う文字列で同じファイル» を作り、PathKey の正規化 (小文字化と区切りの
        // 統一) では吸収できないため、ファイルシステムに «同じものか» を直接聞く。
        if (std::error_code ec; std::filesystem::equivalent(
                util::path_util::FromUtf8(it->second),
                util::path_util::FromUtf8(absPath), ec) && !ec) {
            // 実体は 1 つ。guid→path は先に入った表記を保ち、逆引きだけ増やす。
            SetMappingLocked(Db().pathToGuid, key, guid);
            return;
        }
        // エンジン内蔵 Assets とプロジェクト Assets に配られた同じアセット。
        // 衝突ではないので記録も警告もせず、プロジェクト側を «実体» として採用する。
        if (IsSameAssetCopyLocked(it->second, absPath)) {
            if (IsUnderProjectAssetsLocked(absPath)
                && !IsUnderProjectAssetsLocked(it->second)) {
                SetMappingLocked(Db().guidToPath, guid, NormalizePath(absPath));
            }
            // 逆引きはどちらのパスからも引けてよい。参照はパスで来ることがある。
            SetMappingLocked(Db().pathToGuid, key, guid);
            return;
        }
        FBZZ_LOG_ERROR("AssetDatabase: duplicate guid [%s]\n  kept: %s\n  dup : %s",
                       guid.c_str(), it->second.c_str(), absPath.c_str());
        RecordConflictLocked(guid, it->second, NormalizePath(absPath));
        return;
    }
    SetMappingLocked(Db().guidToPath, guid, NormalizePath(absPath));
    SetMappingLocked(Db().pathToGuid, key, guid);
}

}

bool AssetDatabase::ShouldHaveMeta(std::string_view lowerFileName)
{
    // 拡張子を持たないものは対象外。`.gitignore` のような管理ファイルと `LICENSE` の
    // ような無拡張ファイルがここに落ちる。`.playmode_snapshot.scene` のようにドット
    // 始まりでも拡張子を持つ実アセットがあるため「ドット始まりは全部除外」にはできない。
    const size_t dot = lowerFileName.rfind('.');
    if (dot == std::string_view::npos || dot == 0) {
        return false;
    }
    const std::string_view ext = lowerFileName.substr(dot);

    // 拡張子として妥当な形だけを通す。EncodeGuidRefs はドキュメント中の全文字列に
    // この判定を掛けるため、`Player.001` や `Score: 0.5` のような値までアセット候補
    // としてディスクを叩きに行かないよう、英字を含む短い英数字列に限る。
    if (ext.size() < 2 || ext.size() > 17) {
        return false;
    }
    bool hasAlpha = false;
    for (const char c : ext.substr(1)) {
        const auto uc = static_cast<unsigned char>(c);
        if (!std::isalnum(uc)) {
            return false;
        }
        if (std::isalpha(uc)) {
            hasAlpha = true;
        }
    }
    if (!hasAlpha) {
        return false;
    }

    // 許可リストではなく除外リストにする。「Asset Browser には出るし Inspector でも
    // 選べるのに ShouldHaveMeta に無く、guid が振られないので参照が壊れる」不具合を
    // 拡張子を足すたびに繰り返してきた (Docs/design/audio-system.md の .flac)。
    // .md / .txt / .pdf のような資料も含め、原本は等しく GUID を持たせ、
    // 再生成できる派生物だけを名指しで除外する。
    static constexpr std::string_view kExcludedExts[] = {
        META_EXTENSION,
        // import / shader compile の生成物。GUID は原本の GUID から導出される (DeriveGuid)。
        FZASSET_EXTENSION, ".mesh", ".skel", ".cso",
        // ビルド生成物と作業用の一時ファイル。
        ".dll", ".lib", ".pdb", ".exp", ".ilk", ".exe", ".tmp", ".bak",
    };
    for (const auto e : kExcludedExts)
        if (ext == e) {
            return false;
        }

    // ScriptCodeGen の出力。原本の .hpp から再生成されるので独立した GUID を持たない。
    static constexpr std::string_view kExcludedSuffixes[] = { ".generated.hpp" };
    for (const auto s : kExcludedSuffixes)
        if (lowerFileName.size() >= s.size()
            && lowerFileName.substr(lowerFileName.size() - s.size()) == s) {
            return false;
        }

    // 原子的な保存の途中経過 (`Stage_01.scene.tmp.<pid>.<hash>`)。一時名は .tmp の
    // «後ろ» に pid とハッシュを足すため、末尾の `.tmp` 判定では足りず拡張子として
    // 見えるのは `.<hash>` になる。英字を含む短い英数字列なので上の書式検査を通って
    // しまい、rename で消える相手に .meta を発行して孤児が残る。
    if (lowerFileName.find(".tmp.") != std::string_view::npos) {
        return false;
    }

    return true;
}

bool AssetDatabase::ShouldHaveFolderMeta(std::string_view folderName)
{
    if (folderName.empty()) {
        return false;
    }

    // ドット始まりは VCS / エディター内部の管理ディレクトリ (.git / .import_presets 等)。
    if (folderName.front() == '.') {
        return false;
    }

    // 再生成される中間・出力物。guid を振っても参照先として意味を持たない。
    static constexpr std::string_view kExcluded[] = {
        "library", "build", "temp", "obj", "bin", "intermediate", "compiled",
    };
    std::string lower;
    lower.reserve(folderName.size());
    for (const char c : folderName) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    for (const auto e : kExcluded)
        if (lower == e) {
            return false;
        }

    return true;
}

std::string AssetDatabase::GenerateGuid()
{
    // 新しい GUID を 1 つ作る。呼ばれるスレッド: 限定しない (インポートのワーカーが複数同時に呼ぶことがある)。
    // 共有するのは乱数生成器 gen だけ。std::mt19937_64 は内部に状態を持ち、operator() を同時に呼ぶとその状態を壊す (データ競合)。そこで専用のミューテックス genMutex で守る。
    // 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、少なくとも 1 つが書き込みであること。C++ では未定義動作になる。
    // このロックは索引用の Db().mutex とは別物で、他のロックと同時に取ることは無い (取る順序の問題が起きない)。
    // 128bit 乱数 → 32 桁 hex。暗号強度は不要なので mt19937_64 で足りる。
    static std::mt19937_64 gen{ std::random_device{}() };
    static std::mutex genMutex;
    // hi と lo の 2 回の gen() を同じロックの中で行う。ロックを分けると、別のスレッドの呼び出しが間に入っても壊れはしないが、1 つの GUID の 2 つの半分が不揃いに混ざらないよう、1 件ぶんをまとめて取るほうが分かりやすい。
    std::lock_guard lock(genMutex);
    const uint64_t hi = gen();
    const uint64_t lo = gen();
    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(hi),
                  static_cast<unsigned long long>(lo));
    return std::string(buf, 32);
}

std::string AssetDatabase::DeriveGuid(std::string_view sourceGuid, std::string_view subKey)
{
    if (sourceGuid.empty() || subKey.empty()) {
        return {};
    }

    // FNV-1a を 2 系統 (offset basis 違い) で回して 128bit を作る。GuidRefCodec /
    // FbxMetaSerializer が既に FNV-1a を使っており、新しいハッシュを持ち込まずに済み
    // 実装の妥当性を読み手が確かめやすい。
    constexpr uint64_t kPrime = ::fbzz::util::FNV1A_64_PRIME;
    auto fold = [&](uint64_t hash) {
        for (const char c : sourceGuid) {
            hash ^= static_cast<unsigned char>(c);
            hash *= kPrime;
        }
        hash ^= '/';
        hash *= kPrime;
        for (const char c : subKey) {
            hash ^= static_cast<unsigned char>(c);
            hash *= kPrime;
        }
        return hash;
    };
    const uint64_t hi = fold(::fbzz::util::FNV1A_64_OFFSET_BASIS);
    const uint64_t lo = fold(::fbzz::util::FBZZ_STABLE_HASH_BASIS); // 128 ビットの下位は別の種で畳む。保存済みの導出 GUID と同じ値を保つ

    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(hi),
                  static_cast<unsigned long long>(lo));
    return std::string(buf, 32);
}

/// @brief 状態の mutex を呼び出し側が保持している前提の実体。
/// @note Init は索引の登録中にロックを持つため、そこから公開 API を呼ぶと std::mutex は
/// @note 再帰不可なのでデッドロックする。分けて内部専用にすることでそれを避ける。
static void IndexBakedLibraryLocked(const std::string& libraryBakedRoot)
{
    namespace fs = std::filesystem;
    if (libraryBakedRoot.empty()) {
        return;
    }
    const fs::path root = util::path_util::FromUtf8(libraryBakedRoot);
    if (!util::file_io::Exists(root)) {
        return;
    }

    size_t indexed = 0;

    // `Library/Baked/<sourceGuid>/<subKey...>`
    // ディレクトリ名がそのまま原本の GUID。.meta は読まない (存在しない)。
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), last; !ec && it != last; it.increment(ec)) {
        std::error_code dirEc;
        if (!it->is_directory(dirEc) || dirEc) {
            continue;
        }

        const std::string sourceGuid =
            util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(it->path().filename()));
        // guid ディレクトリ以外は無視
        if (sourceGuid.size() != 32) {
            continue;
        }

        for (const fs::path& file : util::dir_util::ListFilesRecursive(it->path())) {
            const std::string absPath = NormalizePath(util::path_util::ToUtf8(file));
            const std::string ext = util::StringUtils::ToLowerCopy(util::path_util::GetExtension(absPath));
            // 参照されうるものだけ索引する。.fzasset/.mesh/.skel は原本の GUID から
            // 引かれるので個別の GUID を持たない。
            // 画像は .mat が guid: で参照するため索引が要る。
            const AssetKind kind = ClassifyAssetExtension(ext);
            const bool indexable = kind == AssetKind::Animation || kind == AssetKind::Material || IsImageSourceKind(kind);
            if (!indexable) {
                continue;
            }

            // 専用の error_code を使う。外側のイテレータ用 ec を使い回すと、relative の
            // 失敗でループ条件 (!ec) が偽になり走査が途中で止まる。
            std::error_code relEc;
            const std::string subKey = util::path_util::NormalizePathSeparators(
                util::path_util::ToUtf8(fs::relative(file, it->path(), relEc)));
            if (relEc || subKey.empty()) {
                continue;
            }

            RegisterLocked(AssetDatabase::DeriveGuid(sourceGuid, subKey), absPath);
            ++indexed;
        }
    }

    if (indexed > 0)
        FBZZ_LOG_INFO("AssetDatabase: indexed %zu baked sub-assets under [%s]",
                      indexed, libraryBakedRoot.c_str());
}

void AssetDatabase::IndexBakedLibrary(const std::string& libraryBakedRoot)
{
    std::lock_guard lock(Db().mutex);
    IndexBakedLibraryLocked(libraryBakedRoot);
}

namespace {

/// @brief 共有ルートには Assets ディレクトリ自体、または配置済みの EngineAssets の親を指定できる。
std::string NormalizeSharedAssetsRoot(const std::string& sharedAssetsRoot)
{
    if (sharedAssetsRoot.empty()) {
        return {};
    }

    std::filesystem::path root = util::path_util::FromUtf8(sharedAssetsRoot);
    std::error_code error;
    const std::filesystem::path nestedAssets = ProjectAssetsDirPath(root);
    if (std::filesystem::is_directory(nestedAssets, error) && !error) {
        root = nestedAssets;
    }

    error.clear();
    const auto canonical = std::filesystem::weakly_canonical(root, error);
    root = error ? root.lexically_normal() : canonical;

    std::string normalized = NormalizePath(util::path_util::ToUtf8(root));
    if (!normalized.empty() && normalized.back() != '/') {
        normalized.push_back('/');
    }
    return normalized;
}

/// @brief 共有アセットのインデックスには既存のメタデータだけを使う。
/// @note この処理はファイルを修復・書き込みしない。
void IndexSharedAssetsLocked()
{
    namespace fs = std::filesystem;
    if (Db().sharedAssetsRoot.empty()) {
        return;
    }

    const fs::path root = util::path_util::FromUtf8(Db().sharedAssetsRoot);
    std::error_code error;
    if (!fs::is_directory(root, error) || error) {
        FBZZ_LOG_WARN("AssetDatabase: shared Engine assets unavailable [%s]",
                      Db().sharedAssetsRoot.c_str());
        return;
    }

    const auto indexFile = [](const std::string& absPath) {
        const std::string filename = util::StringUtils::ToLowerCopy(util::path_util::GetFilename(absPath));
        if (!AssetDatabase::ShouldHaveMeta(filename)) {
            return;
        }
        const std::string guid = ReadGuidFromMeta(MetaSidecarPath(absPath));
        if (!guid.empty()) {
            RegisterSharedLocked(guid, absPath);
        }
    };

    fs::recursive_directory_iterator it(
        root, fs::directory_options::skip_permission_denied, error);
    const fs::recursive_directory_iterator last;
    while (!error && it != last) {
        const fs::directory_entry& entry = *it;
        if (entry.is_regular_file(error) && !error) {
            const std::string absPath =
                NormalizePath(util::path_util::ToUtf8(entry.path()));
            if (!IsMetaSidecarPath(absPath)) {
                indexFile(absPath);
            }
        } else if (error) {
            break;
        }
        it.increment(error);
    }
    if (error) {
        ClearSharedMappingsLocked();
        FBZZ_LOG_ERROR("AssetDatabase: shared Engine asset scan failed [%s]",
                       error.message().c_str());
        return;
    }

    error.clear();
    fs::recursive_directory_iterator dirIt(
        root, fs::directory_options::skip_permission_denied, error);
    while (!error && dirIt != last) {
        const fs::directory_entry& entry = *dirIt;
        std::error_code directoryError;
        if (entry.is_directory(directoryError) && !directoryError) {
            const std::string name = util::path_util::ToUtf8(entry.path().filename());
            if (!AssetDatabase::ShouldHaveFolderMeta(name)
                || IsGeneratedModelPackageDir(entry.path())) {
                dirIt.disable_recursion_pending();
            } else {
                const std::string absPath =
                    NormalizePath(util::path_util::ToUtf8(entry.path()));
                const std::string guid = ReadGuidFromMeta(MetaSidecarPath(absPath));
                if (!guid.empty()) {
                    RegisterSharedLocked(guid, absPath);
                }
            }
        }
        dirIt.increment(error);
    }
    if (error) {
        ClearSharedMappingsLocked();
        FBZZ_LOG_ERROR("AssetDatabase: shared Engine folder scan failed [%s]",
                       error.message().c_str());
    }
}

}

void AssetDatabase::Init(const std::string& assetsRoot)
{
    Init(assetsRoot, {});
}

namespace {

/// @brief .meta を持つべき 1 件のパスと、そこから読んだ GUID。
struct MetaRead {
    std::string path; ///< .meta を持つ対象のパス。
    std::string guid; ///< .meta から読んだ GUID。
};

/// @brief 索引構築で数えた件数 (ログにだけ出す)。
struct IndexScanStats {
    size_t healed = 0; ///< .meta を新規発行して修復した件数。
    size_t orphans = 0; ///< 本体の無い孤児 .meta の件数。
};

/// @brief .meta を持つべきファイルを集め、GUID を読む。件数が多ければワーカーで並列に読む。
/// @param[in] files 走査したファイルの一覧。
/// @return 探索順に並んだ、.meta を持つべき対象と GUID。
std::vector<MetaRead> ReadAllMetaGuids(const std::vector<std::filesystem::path>& files)
{
    // 全ファイルの .meta から GUID を読む。Init が索引の mutex を取る「前」に呼ぶ。
    // 呼ばれるスレッド: Init を呼んだスレッド (メインスレッド)。件数が多いときは TaskSystem のワーカーへ読み込みを分担させ、このスレッドは完了を待つ。
    // ワーカーが触るのは metaReads の自分の担当の添字だけ (i = reader, reader + readerCount, ...) で、互いに重ならないので、ロックは要らない。
    // 同じ vector でも、別々の要素への書き込みはデータ競合にならない (同じメモリ位置ではないため)。
    std::vector<MetaRead> metaReads;
    metaReads.reserve(files.size());
    for (const auto& file : files) {
        const std::string path = NormalizePath(util::path_util::ToUtf8(file));
        if (AssetDatabase::ShouldHaveMeta(util::StringUtils::ToLowerCopy(util::path_util::GetFilename(path)))) {
            metaReads.push_back({path, {}});
        }
    }
    // ワーカーで実行するのは独立した読み込みだけ。修復と重複時の採用順は探索順を保つ。
    // キュー内のアセット処理と共有プールがデッドロックしないよう、状態の mutex を取る前に完了を待つ。
    // 64 件未満なら、スレッドへ渡す手間 (キューへの投入と待ち) のほうが読み込み自体より高くつくので、このスレッドだけで読む。
    // 最大 8 本に絞るのは、ディスク読み込みが主なので、これ以上増やしても速くならず、他のジョブ (描画の準備など) を止めてしまうため。
    const size_t readerCount = metaReads.size() < 64 ? 0
        : static_cast<size_t>((std::min)(8, TaskSystem::WorkerCount()));
    std::vector<std::future<void>> reads;
    // 最初に起きた例外。ワーカーの例外も、投入の失敗 (メモリ不足など) も、全員の完了を待ってから投げ直すために覚えておく。
    std::exception_ptr firstError;
    for (size_t reader = 0; reader < readerCount; ++reader) {
        // ラムダは参照 ([&]) で metaReads を持つ。ワーカーは下の待ちで全員の完了を確かめるまでに必ず終わるので、metaReads が先に破棄されることは無い。
        // Submit が返す future は、ワーカーの完了と、ワーカーが書いた metaReads の中身をこのスレッドへ見せるための橋渡しにもなる。
        try {
            reads.push_back(TaskSystem::Submit([&, reader] {
                for (size_t i = reader; i < metaReads.size(); i += readerCount) {
                    metaReads[i].guid = ReadGuidFromMeta(MetaSidecarPath(metaReads[i].path));
                }
            }));
        } catch (...) {
            // 投入済みのワーカーは metaReads を参照して走っている。ここで抜けると metaReads が破棄され、ワーカーが破棄済みのメモリを触る。投入を打ち切って、下の待ちへ進む。
            firstError = std::current_exception();
            break;
        }
    }
    if (readerCount == 0) {
        for (auto& meta : metaReads) {
            meta.guid = ReadGuidFromMeta(MetaSidecarPath(meta.path));
        }
    }
    // 全ワーカーの完了を待つ。呼び出し側 (Init) は、まだ Db().mutex を取っていない。
    // 取ってから待つと、ワーカーが同じ mutex を要る処理を持っていたときに、ワーカーは mutex 待ち・このスレッドはワーカー待ちで、互いに待ち合うデッドロックになる。それを避けるため、待ちは索引のロックを取る前に済ませてある。
    // get() はワーカー内で例外が出ていれば、それをここへ再送する。
    // 先頭の get() が投げたときに、そのまま関数を抜けてはいけない。まだ走っている残りのワーカーが、関数の終了で破棄される metaReads (と readerCount) を触り続け、破棄済みのメモリへのアクセスになる。
    // そこで例外は覚えておき、全ての future を待ち切ってから投げ直す。
    for (auto& read : reads) {
        try {
            read.get();
        } catch (...) {
            if (!firstError) {
                firstError = std::current_exception();
            }
        }
    }
    if (firstError) {
        std::rethrow_exception(firstError);
    }
    return metaReads;
}

/// @brief 索引を空にして、Assets と共有アセットのルートを設定し直す。mutex を保持して呼ぶ。
/// @param[in] assetsRoot Assets フォルダーのパス。
/// @param[in] sharedAssetsRoot 共有アセットのルート。空なら無し。
void ResetIndexLocked(const std::string& assetsRoot, const std::string& sharedAssetsRoot)
{
    ++Db().revision;
    Db().guidToPath.clear();
    Db().pathToGuid.clear();
    Db().sharedGuidToPath.clear();
    Db().sharedPathToGuid.clear();
    Db().ambiguousSharedGuids.clear();
    Db().movedPathAliases.clear();
    Db().conflicts.clear();
    Db().assetsRoot = NormalizePath(assetsRoot);
    if (!Db().assetsRoot.empty() && Db().assetsRoot.back() != '/') {
        Db().assetsRoot.push_back('/');
    }
    Db().sharedAssetsRoot = NormalizeSharedAssetsRoot(sharedAssetsRoot);
    g_projectRootVersion.fetch_add(1, std::memory_order_release);
}

/// @brief .meta を持つべき対象を 1 件索引する (ファイル / フォルダ共通)。GUID が無ければ新規発行する。
/// @param[in] absPath 対象のパス。
/// @param[in] guid .meta から読んだ GUID。空なら新規発行する。
/// @param[in,out] stats 修復件数を加算する。
void IndexMetaTargetLocked(const std::string& absPath, std::string guid, IndexScanStats& stats)
{
    const std::string metaPath = MetaSidecarPath(absPath);
    if (guid.empty()) {
        // 配布時に生成した .fztc などには元から .meta が無い。起動時の走査で永続 ID を新規発行しない。
        if (!util::package_user_data::Root().empty()) {
            return;
        }
        // モデル原本は Import 実行時に GUID を確定する。AssetBrowser を開いただけで
        // 原本の隣に .meta を生成すると、未 Import と Import 済みの境界が崩れる。
        if (asset::IsModelSourcePath(absPath)) {
            return;
        }
        // 自己修復: .meta が無い / guid が無い対象に新規発行する。
        guid = AssetDatabase::GenerateGuid();
        if (!WriteGuidToMeta(metaPath, guid)) {
            FBZZ_LOG_WARN("AssetDatabase: cannot write meta [%s]", metaPath.c_str());
            return;
        }
        ++stats.healed;
    }
    RegisterLocked(guid, absPath);
}

/// @brief ファイルを探索順に索引し、孤児 .meta を数える。
/// @param[in] files 走査したファイルの一覧。
/// @param[in,out] metaReads ReadAllMetaGuids の結果 (GUID は移して使う)。
/// @param[in,out] stats 修復件数と孤児件数を加算する。
void IndexFilesLocked(const std::vector<std::filesystem::path>& files, std::vector<MetaRead>& metaReads,
                      IndexScanStats& stats)
{
    size_t metaIndex = 0;
    for (const std::filesystem::path& p : files) {
        const std::string absPath = NormalizePath(util::path_util::ToUtf8(p));
        // 孤児 .meta の検出は索引構築と同じ 1 パスで行う (件数はログにだけ出す)。
        if (IsMetaSidecarPath(absPath)) {
            if (IsOrphanMeta(p)) {
                ++stats.orphans;
            }
            continue;
        }

        if (!AssetDatabase::ShouldHaveMeta(util::StringUtils::ToLowerCopy(util::path_util::GetFilename(absPath)))) {
            continue;
        }
        IndexMetaTargetLocked(absPath, std::move(metaReads[metaIndex++].guid), stats);
    }
}

/// @brief フォルダの .meta を索引する。
/// @param[in] root Assets フォルダーのパス。
/// @param[in,out] stats 修復件数を加算する。
void IndexFolderMetasLocked(const std::filesystem::path& root, IndexScanStats& stats)
{
    namespace fs = std::filesystem;
    // フォルダの .meta
    // フォルダも参照される (デフォルト保存先・検索スコープ)。パスで覚えるとリネームや
    // 移動で参照が切れるため、ファイルと同じ guid 方式に揃える。走査はファイルと分けて
    // いる (ListFilesRecursive がファイルのみを返すため)。
    // range-for は begin() が反復子のコピーを返すため disable_recursion_pending が
    // 効かない。除外フォルダの配下を辿らないよう、明示的な while ループで回す。
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator last;
    while (!ec && it != last) {
        const fs::directory_entry& entry = *it;

        std::error_code dirEc;
        if (entry.is_directory(dirEc) && !dirEc) {
            const fs::path&   dir  = entry.path();
            const std::string name = util::path_util::ToUtf8(dir.filename());
            // 除外フォルダと、モデルインポートの従属フォルダは配下ごと辿らない。
            if (!AssetDatabase::ShouldHaveFolderMeta(name) || IsGeneratedModelPackageDir(dir)) {
                it.disable_recursion_pending();
            }
            else {
                IndexMetaTargetLocked(NormalizePath(util::path_util::ToUtf8(dir)),
                    ReadGuidFromMeta(MetaSidecarPath(util::path_util::ToUtf8(dir))), stats);
            }
        }

        it.increment(ec);
    }
    if (ec) {
        FBZZ_LOG_WARN("AssetDatabase: folder scan stopped [%s]", ec.message().c_str());
    }
}

/// @brief 索引した件数と、孤児 .meta・重複 GUID の警告をログへ出す。
/// @param[in] assetsRoot Assets フォルダーのパス。
/// @param[in] stats 修復件数と孤児件数。
void LogIndexSummaryLocked(const std::string& assetsRoot, const IndexScanStats& stats)
{
    FBZZ_LOG_INFO("AssetDatabase: indexed %zu assets (%zu meta healed, %zu orphan meta kept) under [%s]",
                  Db().guidToPath.size(), stats.healed, stats.orphans, assetsRoot.c_str());
    // 孤児が多い＝本体がローカルに揃っていない (LFS 未取得 / 素材が git 管理外) 状態。
    // 参照切れの原因がここにあると分かるよう、黙って進めずに一度だけ警告する。
    if (stats.orphans > 0)
        FBZZ_LOG_WARN("AssetDatabase: %zu meta have no owner asset. "
                      "References to them stay unresolved until the assets are restored.",
                      stats.orphans);
    // 重複は 1 件ごとにエラーを出しているが、スキャン中の行は起動ログに流れて気づかれない。
    // 総数だけをもう一度、通知バーと同じ文言で残す。
    if (!Db().conflicts.empty())
        FBZZ_LOG_ERROR("AssetDatabase: %zu duplicate guid(s). "
                       "References resolve to one side only \xe2\x80\x94 "
                       "fix them in Tools > Asset Maintenance.",
                       Db().conflicts.size());
}

} // namespace

void AssetDatabase::Init(const std::string& assetsRoot,
                         const std::string& sharedAssetsRoot)
{
    // 索引を作り直す。呼ばれるスレッド: メインスレッド (プロジェクトを開くとき、1 回)。
    // 手順: (1) ロックを取らずにファイル一覧と GUID の読み込み (ワーカーに分担) を済ませる → (2) Db().mutex を取って、索引の書き換えを最後まで保持して行う。
    // こうするのは、重いディスク I/O をロックの中でやると、その間に PathFromGuid などを呼ぶ他スレッドがすべて待たされるため。逆に索引の書き換え中は、他スレッドに途中の状態を見せないよう、ロックを手放さない。
    namespace fs = std::filesystem;
    const fs::path root = util::path_util::FromUtf8(assetsRoot);
    const auto files = util::dir_util::ListFilesRecursive(root);
    std::vector<MetaRead> metaReads = ReadAllMetaGuids(files);
    // ここからは Db() の全フィールドを書き換える。ロックは関数の終わりまで保持する (中で呼ぶ ...Locked 関数は、ロックを取らずに「保持済み」を前提に動く)。
    // std::mutex は同じスレッドが 2 度取るとデッドロックする (再帰ロック不可) ので、... Locked 関数の中で Db().mutex を取り直してはいけない。
    std::lock_guard lock(Db().mutex);
    ResetIndexLocked(assetsRoot, sharedAssetsRoot);

    if (!util::file_io::Exists(root)) {
        FBZZ_LOG_WARN("AssetDatabase: assets root not found [%s]", assetsRoot.c_str());
        IndexSharedAssetsLocked();
        Db().initialized = true;
        return;
    }

    IndexScanStats stats;
    IndexFilesLocked(files, metaReads, stats);
    IndexFolderMetasLocked(root, stats);

    Db().initialized = true;
    LogIndexSummaryLocked(assetsRoot, stats);

    // Library/Baked の生成物を導出 GUID で索引する
    // Assets の後に索引する。生成物の guid は原本の guid から導いた別の値 (.meta の guid とは別) なので、同じ実体が両方にあっても衝突しない。
    if (Db().assetsRoot.size() > 7) {
        const std::string projectRoot = Db().assetsRoot.substr(0, Db().assetsRoot.size() - 7);
        IndexBakedLibraryLocked(projectRoot + "Library/Baked");
    }
    IndexSharedAssetsLocked();
    Db().indexDirty = true;
}

void AssetDatabase::Shutdown()
{
    // 索引を空にする。呼ばれるスレッド: メインスレッド (プロジェクトを閉じるとき)。
    // 他のスレッドが PathFromGuid などで読んでいる最中に消えないよう、全体をロックで守る。
    std::lock_guard lock(Db().mutex);
    if (Db().initialized || !Db().guidToPath.empty() || !Db().pathToGuid.empty()
        || !Db().sharedGuidToPath.empty() || !Db().sharedPathToGuid.empty()
        || !Db().ambiguousSharedGuids.empty() || !Db().movedPathAliases.empty()
        || !Db().sharedAssetsRoot.empty()) {
        ++Db().revision;
    }
    Db().guidToPath.clear();
    Db().pathToGuid.clear();
    Db().sharedGuidToPath.clear();
    Db().sharedPathToGuid.clear();
    Db().ambiguousSharedGuids.clear();
    Db().movedPathAliases.clear();
    Db().conflicts.clear();
    Db().sharedAssetsRoot.clear();
    Db().initialized = false;
}

uint64_t AssetDatabase::Revision()
{
    // 索引の版番号を返す。呼ばれるスレッド: 任意。
    // 値は 1 つの整数だが、atomic ではなくミューテックスで守っている。revision は他の索引の変更と同じロックの中で増えるので、「この番号を見たなら、それまでの変更も見える」ことを保証できるため。
    std::lock_guard lock(Db().mutex);
    return Db().revision;
}

std::string AssetDatabase::PathFromGuid(const std::string& guid)
{
    // GUID からパスを引く。呼ばれるスレッド: 任意 (描画・ロード・エディターなど多くの箇所から)。
    // 引く操作 (find) も、別スレッドの登録 (insert) と重なると表が壊れるので、読み取りでもロックを取る。戻り値は std::string のコピー。参照を返すと、ロックを手放した後に表が書き換わり、ぶら下がった参照になる。
    std::lock_guard lock(Db().mutex);
    const std::string key = util::StringUtils::ToLowerCopy(guid);
    if (const auto it = Db().guidToPath.find(key); it != Db().guidToPath.end()) {
        return it->second;
    }
    if (Db().ambiguousSharedGuids.contains(key)) {
        return {};
    }
    const auto shared = Db().sharedGuidToPath.find(key);
    return shared != Db().sharedGuidToPath.end() ? shared->second : std::string{};
}

std::string AssetDatabase::GuidFromPath(const std::string& absPath)
{
    // パスから GUID を引く。無ければ .meta を作って登録する (自己修復)。呼ばれるスレッド: 任意。
    // ロックを「引く」「登録する」の 2 か所に分け、その間のファイル入出力 (.meta の読み書き) はロックの外で行う。ファイル入出力は遅く、ロックを持ったままだと他スレッドの参照がすべて止まるため。
    // 代償として、ロックを手放している間に別のスレッドが同じパスを処理し得る (確認してから実行までの隙間)。登録は RegisterLocked が重複を検出して扱う。
    // .meta の「読んで無ければ書く」は EnsureGuidInMeta が専用のミューテックスで直列化するので、同じパスを同時に処理しても GUID は 1 つに決まる。
    const std::string existingGuid = TryGetGuidFromPath(absPath);
    if (!existingGuid.empty()) {
        return existingGuid;
    }

    {
        // 引く側のロック。共有アセットの配下かどうかを索引の表で判定する間だけ取る。ここで手放して、以降の存在確認とファイル入出力はロック無しで行う。
        std::lock_guard lock(Db().mutex);
        if (IsUnderSharedAssetsLocked(absPath)) {
            return {};
        }
    }

    // 未登録: インデックス構築後に追加されたアセット。自己修復して登録する。
    // 実在しないパスに .meta を作らないよう必ず存在確認する。
    if (!util::file_io::Exists(absPath)) {
        return {};
    }

    if (util::dir_util::IsDirectory(absPath)) {
        const std::filesystem::path dir = util::path_util::FromUtf8(absPath);
        if (!ShouldHaveFolderMeta(util::path_util::ToUtf8(dir.filename()))) {
            return {};
        }
        if (IsGeneratedModelPackageDir(dir)) {
            return {};
        }
    } else {
        if (!ShouldHaveMeta(util::StringUtils::ToLowerCopy(util::path_util::GetFilename(absPath)))) {
            return {};
        }
    }

    const std::string guid = EnsureGuidInMeta(MetaSidecarPath(absPath));
    if (guid.empty()) {
        return {};
    }
    // 再びロックを取って、確定した GUID を索引へ登録する。.meta への書き込みが済んだ後に登録するので、索引にあって .meta が無い、という食い違いは起きない。
    std::lock_guard lock(Db().mutex);
    RegisterLocked(guid, absPath);
    return guid;
}

std::string AssetDatabase::EnsureGuidMetaUnindexed(const std::string& absPath)
{
    // 索引へ載せずに .meta と GUID だけを確保する。呼ばれるスレッド: 任意 (インポートのワーカーなど)。
    // Db().mutex を取るのは共有アセットの判定の間だけ。.meta の読み書きはその外で行う (遅いファイル入出力で索引の参照を止めないため)。
    // 「読んで無ければ書く」は EnsureGuidInMeta が専用のミューテックスで直列化するので、同じパスを 2 つのスレッドが同時に渡しても GUID は 1 つに決まる。
    {
        std::lock_guard lock(Db().mutex);
        if (IsUnderSharedAssetsLocked(absPath)) {
            return ReadGuidFromMeta(MetaSidecarPath(absPath));
        }
    }
    if (!util::file_io::Exists(absPath)) {
        return {};
    }
    return EnsureGuidInMeta(MetaSidecarPath(absPath));
}

std::string AssetDatabase::TryGetGuidFromPath(const std::string& absPath)
{
    // パスから GUID を引く (参照専用。.meta を新規作成しない)。呼ばれるスレッド: 任意。
    // 前半はロックの中で表を引くだけ (速い)。表に無いときだけロックを外してファイルを読み、最後に再びロックを取って登録する。ファイルの読み込みを他スレッドの参照とぶつけないための分割。
    {
        // 前半: 索引の 3 つの表 (本体・共有・移動の別名) を、ロックを持ったまま続けて引く。表同士の整合が取れた状態を見るため、まとめて 1 回のロックにしている。
        std::lock_guard lock(Db().mutex);
        const std::string key = PathKey(absPath);
        const auto it = Db().pathToGuid.find(key);
        if (it != Db().pathToGuid.end()) {
            return it->second;
        }
        const auto shared = Db().sharedPathToGuid.find(key);
        if (shared != Db().sharedPathToGuid.end()
            && !Db().ambiguousSharedGuids.contains(shared->second)) {
            return shared->second;
        }
        const auto alias = Db().movedPathAliases.find(key);
        if (alias != Db().movedPathAliases.end()) {
            return alias->second;
        }
    }

    // 参照系では .meta を新規作成しない。既存の .meta だけを読む。
    if (!util::file_io::Exists(absPath)) {
        return {};
    }
    const std::string guid = ReadGuidFromMeta(MetaSidecarPath(absPath));
    if (guid.empty()) {
        return {};
    }

    // 後半: .meta から読んだ GUID を索引へ登録する。登録の書き込みは必ずロックの中で行う。
    std::lock_guard lock(Db().mutex);
    if (IsUnderSharedAssetsLocked(absPath)) {
        RegisterSharedLocked(guid, absPath);
        return Db().ambiguousSharedGuids.contains(guid) ? std::string{} : guid;
    }
    RegisterLocked(guid, absPath);
    return guid;
}

void AssetDatabase::OnAssetMoved(const std::string& oldAbsPath, const std::string& newAbsPath)
{
    // アセットが移動・改名されたときに索引を付け替える。呼ばれるスレッド: メインスレッド (エディターのファイル操作の後)。
    // 旧パスの削除と新パスの追加を 1 回のロックの中で行うので、他のスレッドが「旧パスは無く新パスも無い」という途中の状態を見ることは無い。
    std::lock_guard lock(Db().mutex);

    // 単一ファイル、または移動元フォルダ自身の GUID を先に付け替える。フォルダにも
    // .meta を発行しているため、フォルダ参照は配下のファイルとは別の GUID を持つ
    // (配下だけを更新するとフォルダ自身の参照が切れるため、フォルダの索引も更新する)。
    const auto it = Db().pathToGuid.find(PathKey(oldAbsPath));
    if (it != Db().pathToGuid.end()) {
        const std::string guid = it->second;
        SetMappingLocked(Db().movedPathAliases, PathKey(oldAbsPath), guid);
        Db().pathToGuid.erase(it);
        ++Db().revision;
        RegisterLocked(guid, NormalizePath(newAbsPath));
        // ファイルの移動ならここで完了。ディレクトリなら配下も続けて更新する。
        if (!util::dir_util::IsDirectory(newAbsPath)) {
            return;
        }
    }

    // ディレクトリ移動: 配下に登録された全アセットのパスを一括で付け替える。フォルダ
    // ごと移動しても .meta は中身と一緒に動くため guid は不変で、索引だけ旧プレフィックス
    // から新プレフィックスへ張り替えれば参照は生き続ける。
    const std::string oldPrefixKey = PathKey(oldAbsPath) + "/";
    const std::string newBase      = NormalizePath(newAbsPath) + "/";
    // guid, 新絶対パス
    std::vector<std::pair<std::string, std::string>> moved;
    for (auto iter = Db().pathToGuid.begin(); iter != Db().pathToGuid.end(); ) {
        if (iter->first.rfind(oldPrefixKey, 0) == 0) {
            // 元の大文字小文字を保った登録パスから相対部分を取り出す (キーと同じ長さ)。
            const auto [guidEntry, inserted] = Db().guidToPath.try_emplace(iter->second);
            if (inserted) {
                ++Db().revision;
            }
            const std::string& stored = guidEntry->second;
            SetMappingLocked(Db().movedPathAliases, iter->first, iter->second);
            moved.emplace_back(iter->second, newBase + stored.substr(oldPrefixKey.size()));
            iter = Db().pathToGuid.erase(iter);
            ++Db().revision;
        } else {
            ++iter;
        }
    }
    for (const auto& [guid, newPath] : moved) {
        RegisterLocked(guid, newPath);
    }
}

void AssetDatabase::OnAssetRemoved(const std::string& absPath)
{
    // アセットが削除されたときに索引から外す。呼ばれるスレッド: メインスレッド。ロックは全体を保持する (OnAssetMoved と同じ理由)。
    std::lock_guard lock(Db().mutex);
    Db().indexDirty = true;
    const std::string key = PathKey(absPath);
    const std::string prefix = key + "/";
    std::vector<std::string> removedGuids;

    // 本体と配下を path 索引から取り除く。
    for (auto iter = Db().pathToGuid.begin(); iter != Db().pathToGuid.end(); ) {
        if (iter->first == key || iter->first.rfind(prefix, 0) == 0) {
            removedGuids.push_back(iter->second);
            iter = Db().pathToGuid.erase(iter);
            ++Db().revision;
        } else {
            ++iter;
        }
    }

    // guid → path と、移動直後の旧パス alias も同じ GUID 単位で掃除する。
    for (const std::string& guid : removedGuids) {
        const auto guidIt = Db().guidToPath.find(guid);
        if (guidIt != Db().guidToPath.end()
            && (PathKey(guidIt->second) == key
                || PathKey(guidIt->second).rfind(prefix, 0) == 0)) {
            Db().guidToPath.erase(guidIt);
            ++Db().revision;
        }
    }
    for (auto iter = Db().movedPathAliases.begin(); iter != Db().movedPathAliases.end(); ) {
        const bool sameTree = iter->first == key || iter->first.rfind(prefix, 0) == 0;
        const bool sameGuid = std::find(removedGuids.begin(), removedGuids.end(), iter->second)
                              != removedGuids.end();
        if (sameTree || sameGuid) {
            iter = Db().movedPathAliases.erase(iter);
            ++Db().revision;
        } else {
            ++iter;
        }
    }

    // 消えた実体を巻き込んだ衝突は、もう衝突ではない。
    std::erase_if(Db().conflicts, [&](const GuidConflict& c) {
        const std::string dupKey  = PathKey(c.duplicatePath);
        const std::string keptKey = PathKey(c.keptPath);
        return dupKey == key || dupKey.rfind(prefix, 0) == 0
            || keptKey == key || keptKey.rfind(prefix, 0) == 0;
    });
}

std::vector<AssetDatabase::GuidConflict> AssetDatabase::GuidConflicts()
{
    // 重複 GUID の一覧を返す。呼ばれるスレッド: 任意 (エディターの通知バーなど)。コピーを返すので、呼び出し側はロックの外で自由に使える。
    std::lock_guard lock(Db().mutex);
    // 記録した後にどちらかが消えた / 振り直された場合を、読み出しのたびに落とす。
    // 衝突が解けるきっかけ (外部ツールでの削除、手での .meta 編集) は索引を通らずに
    // 起きるため、「まだ残っているか」の判定は結局ディスクを読むしかなく、読む場所を
    // ここ 1 つに寄せる。
    std::erase_if(Db().conflicts, [](const GuidConflict& c) {
        return ReadGuidFromMeta(MetaSidecarPath(c.keptPath)) != c.guid
            || ReadGuidFromMeta(MetaSidecarPath(c.duplicatePath)) != c.guid;
    });
    return Db().conflicts;
}

size_t AssetDatabase::GuidConflictCount()
{
    // 重複 GUID の件数。呼ばれるスレッド: 任意。件数だけ欲しい呼び出しで、一覧のコピーを避けるためのもの。
    std::lock_guard lock(Db().mutex);
    return Db().conflicts.size();
}

namespace {

/// @note import 生成物のコンテナ `Library/Baked/<guid>/` を新しい guid の名前へ移す。
/// @note 生成物が無い (未 import / 生成物を持たない種類) 場合も成功として扱う。
/// @note 状態の mutex を «取っていない» 状態で呼ぶこと。AssetsRoot() が内部でロックを取る。
bool MoveBakedContainer(const std::string& oldGuid, const std::string& newGuid)
{
    if (oldGuid.empty() || newGuid.empty() || oldGuid == newGuid) {
        return true;
    }

    const std::string assetsRoot = AssetDatabase::AssetsRoot();
    // "Assets/"
    constexpr size_t  kAssetsLen = 7;
    if (assetsRoot.size() <= kAssetsLen) {
        return true;
    }

    const std::string bakedRoot = assetsRoot.substr(0, assetsRoot.size() - kAssetsLen)
                                + "Library/Baked/";
    const std::string src = bakedRoot + oldGuid;
    const std::string dst = bakedRoot + newGuid;
    if (!util::file_io::Exists(src)) {
        return true;
    }

    // 新 guid は 128bit 乱数。既に居るのは «移送済み» か本物の衝突かの区別が付かない。
    // どちらにせよ上書きは生成物を壊すので、振り直しごと失敗させる。
    if (util::file_io::Exists(dst)) {
        return false;
    }

    return util::file_io::Rename(util::path_util::FromUtf8(src),
                                    util::path_util::FromUtf8(dst));
}

}

bool AssetDatabase::ReassignGuid(const std::string& absPath, std::string& outNewGuid)
{
    // 既存アセットの GUID を新しく振り直す (重複 GUID の解消用)。呼ばれるスレッド: メインスレッド (エディターの Asset Maintenance)。
    // 手順は「共有判定 (ロック) → ファイル操作 (ロック無し) → 索引の付け替え (ロック)」。ファイルの移動と .meta の書き換えは遅く、失敗の巻き戻しもあるため、ロックの外で行う。
    // その間に別スレッドが旧 GUID を引いても、まだ索引は旧い状態のままで、矛盾した中間状態は見えない。
    {
        std::lock_guard lock(Db().mutex);
        if (IsUnderSharedAssetsLocked(absPath)) {
            FBZZ_LOG_WARN("AssetDatabase: cannot reassign read-only Engine guid [%s]",
                          absPath.c_str());
            return false;
        }
    }
    if (!util::file_io::Exists(absPath)) {
        return false;
    }

    const std::string metaPath = MetaSidecarPath(absPath);
    const std::string oldGuid  = ReadGuidFromMeta(metaPath);
    const std::string newGuid  = GenerateGuid();

    // guid は参照キーであると同時に import 生成物の «置き場所» でもある
    // (`Library/Baked/<guid>/`)。.meta だけ書き換えると生成物が迷子になり、起動の
    // たびに «未 import» と判定されて焼き直しが走り続けるため、先に move し、
    // 失敗したら guid も振り直さない。
    if (!MoveBakedContainer(oldGuid, newGuid)) {
        FBZZ_LOG_ERROR("AssetDatabase: cannot move baked container [%s -> %s]",
                       oldGuid.c_str(), newGuid.c_str());
        return false;
    }

    // .meta の他セクション (importer 設定) は WriteGuidToMeta が残す。
    if (!WriteGuidToMeta(metaPath, newGuid)) {
        FBZZ_LOG_ERROR("AssetDatabase: cannot rewrite meta [%s]", metaPath.c_str());
        // .meta が旧 guid のままなので戻す
        MoveBakedContainer(newGuid, oldGuid);
        return false;
    }

    // 最後にまとめて索引を付け替える。ファイル側 (.meta と Library/Baked) が新 GUID になった後に行うので、索引だけが先に新 GUID になる食い違いは起きない。
    std::lock_guard lock(Db().mutex);
    const std::string key = PathKey(absPath);

    // 旧 guid の guid→path は «先勝ちした別の実体» を指していることがある。
    // 自分が指されている場合だけ外す。
    if (const auto it = Db().pathToGuid.find(key); it != Db().pathToGuid.end()) {
        if (const auto g = Db().guidToPath.find(it->second);
            g != Db().guidToPath.end() && PathKey(g->second) == key) {
            Db().guidToPath.erase(g);
            ++Db().revision;
        }
        Db().pathToGuid.erase(it);
        ++Db().revision;
    }
    RegisterLocked(newGuid, absPath);

    std::erase_if(Db().conflicts, [&](const GuidConflict& c) {
        return PathKey(c.duplicatePath) == key || PathKey(c.keptPath) == key;
    });

    // 自分が先勝ち側だった場合、旧 guid の席が空く。同じ guid で弾かれていた実体を
    // 入れ直さないと、衝突を解いたのに誰も索引に載っていない状態になる。
    if (!oldGuid.empty()) {
        std::vector<std::string> pending;
        for (const GuidConflict& c : Db().conflicts) {
            if (c.guid == oldGuid) {
                pending.push_back(c.duplicatePath);
            }
        }
        for (const std::string& path : pending) {
            if (util::file_io::Exists(path)) {
                RegisterLocked(oldGuid, path);
            }
        }
    }

    outNewGuid = newGuid;
    return true;
}

namespace {

/// @brief 索引が全部読めていることを確かめ、生きている GUID の集合と Library/Baked のパスを得る。
/// @param[out] live 索引に載っている GUID。
/// @param[out] bakedRoot Library/Baked のパス。
/// @param[in,out] result 中止するときに aborted と理由を書く。
/// @return 続行できれば true。
bool CollectLiveGuidsLocked(std::unordered_set<std::string>& live, std::string& bakedRoot,
                            AssetDatabase::BakedSweepResult& result)
{
    // Library/Baked の掃除のために、いま生きている GUID の集合をコピーして集める。名前は Locked だが、中でロックを取る (取って返る) 版。
    // 呼ばれるスレッド: 掃除を始めるスレッド。ロックの中でするのはコピーだけで、フォルダの走査と削除はロックの外で行う (ここから戻った後)。
    std::lock_guard lock(Db().mutex);
    if (!Db().initialized) {
        result.aborted = true;
        result.abortReason = "asset database not initialized";
        return false;
    }
    if (Db().pathToGuid.empty()) {
        result.aborted = true;
        result.abortReason = "asset index is empty";
        return false;
    }
    // "Assets/"
    constexpr size_t kAssetsLen = 7;
    if (Db().assetsRoot.size() <= kAssetsLen) {
        result.aborted = true;
        result.abortReason = "assets root not resolved";
        return false;
    }
    if (!util::file_io::Exists(Db().assetsRoot)) {
        result.aborted = true;
        result.abortReason = "assets root missing on disk";
        return false;
    }
    live.reserve(Db().pathToGuid.size());
    for (const auto& [path, guid] : Db().pathToGuid) {
        live.insert(guid);
    }
    bakedRoot = Db().assetsRoot.substr(0, Db().assetsRoot.size() - kAssetsLen)
              + "Library/Baked";
    return true;
}

/// @brief Library/Baked を走査し、索引に載っていない GUID 名のフォルダーを集める。
/// @param[in] bakedRoot Library/Baked のパス。
/// @param[in] live 索引に載っている GUID。
/// @param[in,out] result 走査数を加算し、走査が止まったら aborted と理由を書く。
/// @param[out] doomed 削除候補のフォルダー。
/// @return 最後まで走査できたら true。
bool FindOrphanedBakedDirs(const std::string& bakedRoot, const std::unordered_set<std::string>& live,
                           AssetDatabase::BakedSweepResult& result, std::vector<std::filesystem::path>& doomed)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    for (fs::directory_iterator it(bakedRoot, ec), last; !ec && it != last; it.increment(ec)) {
        std::error_code dirEc;
        if (!it->is_directory(dirEc) || dirEc) {
            continue;
        }

        // ディレクトリ名が原本の guid。それ以外の名前には触らない。
        const std::string name =
            util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(it->path().filename()));
        if (name.size() != 32) {
            continue;
        }
        if (!std::all_of(name.begin(), name.end(),
                         [](unsigned char c) { return std::isxdigit(c) != 0; })) {
            continue;
        }

        ++result.scanned;
        if (!live.contains(name)) {
            doomed.push_back(it->path());
        }
    }
    if (ec) {
        // 走査が途中で止まった＝ «誰も名乗っていない» の判定が不完全。消さない。
        result.aborted = true;
        result.abortReason = "baked scan failed: " + ec.message();
        return false;
    }
    return true;
}

/// @brief 削除候補のフォルダーを消し (dryRun なら数えるだけ)、結果へ集計する。
/// @param[in] doomed 削除候補のフォルダー。
/// @param[in] dryRun true なら消さずに数える。
/// @param[in,out] result 削除数・解放バイト数・GUID を加算する。
void RemoveOrphanedBakedDirs(const std::vector<std::filesystem::path>& doomed, bool dryRun,
                             AssetDatabase::BakedSweepResult& result)
{
    namespace fs = std::filesystem;
    for (const fs::path& dir : doomed) {
        uint64_t bytes = 0;
        for (const fs::path& file : util::dir_util::ListFilesRecursive(dir)) {
            std::error_code sizeEc;
            const uintmax_t size = fs::file_size(file, sizeEc);
            if (!sizeEc) {
                bytes += static_cast<uint64_t>(size);
            }
        }
        if (!dryRun && !util::dir_util::RemoveAll(dir)) {
            FBZZ_LOG_WARN("AssetDatabase: cannot remove baked container [%s]",
                          util::path_util::ToUtf8(dir).c_str());
            continue;
        }
        ++result.removed;
        result.bytesFreed += bytes;
        result.removedGuids.push_back(
            util::StringUtils::ToLowerCopy(util::path_util::ToUtf8(dir.filename())));
    }
}

} // namespace

AssetDatabase::BakedSweepResult AssetDatabase::SweepOrphanedBaked(bool dryRun)
{
    BakedSweepResult result;

    // 安全弁
    // 索引が «全部読めている» ことだけを条件にする。ここを通れば、載っていない
    // guid は本当に誰も名乗っていない。
    std::unordered_set<std::string> live;
    std::string bakedRoot;
    if (!CollectLiveGuidsLocked(live, bakedRoot, result)) {
        return result;
    }

    if (!util::file_io::Exists(bakedRoot)) {
        return result;
    }

    std::vector<std::filesystem::path> doomed;
    if (!FindOrphanedBakedDirs(bakedRoot, live, result, doomed)) {
        return result;
    }
    RemoveOrphanedBakedDirs(doomed, dryRun, result);

    if (result.removed > 0)
        FBZZ_LOG_INFO("AssetDatabase: %s %zu orphaned baked container(s), %.1f MB (%zu kept)",
                      dryRun ? "would remove" : "removed",
                      result.removed, static_cast<double>(result.bytesFreed) / (1024.0 * 1024.0),
                      result.scanned - result.removed);
    return result;
}

size_t AssetDatabase::Count()
{
    std::lock_guard lock(Db().mutex);
    return Db().guidToPath.size();
}

std::string AssetDatabase::AssetsRoot()
{
    std::lock_guard lock(Db().mutex);
    return Db().assetsRoot;
}

namespace {

/// @note Db().assetsRoot (`<proj>/Assets/`) から `<proj>/` を作る。呼び出し側がロック済みである前提。
std::string ProjectRootLocked()
{
    // "Assets/"
    constexpr size_t kAssetsLen = 7;
    if (Db().assetsRoot.size() > kAssetsLen
        && util::StringUtils::ToLowerCopy(Db().assetsRoot.substr(Db().assetsRoot.size() - kAssetsLen)) == "assets/") {
        return Db().assetsRoot.substr(0, Db().assetsRoot.size() - kAssetsLen);
    }
    return Db().assetsRoot;
}

/// @note TOML の basic string へ落とす。パスは正規化済みで '/' 区切りなので、
/// @note 実質エスケープが要るのは引用符だけだが、規格どおり両方処理する。
std::string TomlQuote(const std::string& value)
{
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (const char c : value) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

}

std::string AssetDatabase::ProjectRoot()
{
    std::lock_guard lock(Db().mutex);
    return ProjectRootLocked();
}

uint64_t AssetDatabase::ProjectRootVersion()
{
    return g_projectRootVersion.load(std::memory_order_acquire);
}

std::string AssetDatabase::GuidFromRef(std::string_view ref)
{
    if (!IsGuidRef(ref)) {
        return {};
    }
    ref.remove_prefix(kGuidPrefix.size());

    // パスヒントとサブアセット接尾辞を落とす。guid は 32 桁 hex 固定なので、
    // 「hex が続く限り」で切れば区切り文字の種類に依存せず取り出せる。
    size_t length = 0;
    while (length < ref.size() && length < 32
           && std::isxdigit(static_cast<unsigned char>(ref[length]))) {
        ++length;
    }
    return util::StringUtils::ToLowerCopy(std::string(ref.substr(0, length)));
}

std::string AssetDatabase::HintFromRef(std::string_view ref)
{
    if (!IsGuidRef(ref)) {
        return {};
    }
    const size_t sep = ref.find(kRefHintSeparator);
    if (sep == std::string_view::npos) {
        return {};
    }
    return std::string(ref.substr(sep + 1));
}

void AssetDatabase::SaveIndexFile()
{
    // 索引をファイル (Library/AssetIndex.toml) へ保存する。呼ばれるスレッド: 任意 (FlushIndexFile 経由で、メインスレッドの定期保存など)。
    // 先にロックの中で索引をコピー (entries) し、ロックを手放してから、並べ替え・文字列の組み立て・ファイル書き込みを行う。遅い処理中にロックを持つと、GUID を引きたい他スレッドが全員止まるため。
    // コピーした時点の内容を書くので、書き込み中に索引が更新されても保存内容は途中の状態にならない (indexDirty は次回の保存で拾われる)。
    // 保存そのものは s_saveMutex で 1 度に 1 スレッドへ絞る。絞らないと、2 つのスレッドが同じ AssetIndex.toml へ同時に書き、中身が混ざる・古いコピーが新しいコピーを上書きする。
    // s_saveMutex は「コピーを取る前」から「書き終わるまで」持つ。コピーの後で取ると、先にコピーしたスレッドが後から書き、古い内容で上書きしうる。
    // 取る順序: s_saveMutex → Db().mutex の一方向だけ。Db().mutex を持ったまま SaveIndexFile を呼ぶ箇所は無い (自分でロックを取るので、持っていれば再帰ロックで止まる)。
    static std::mutex s_saveMutex;
    std::lock_guard saveLock(s_saveMutex);
    // guid, プロジェクト相対パス
    std::vector<std::pair<std::string, std::string>> entries;
    std::string projectRoot;
    {
        // 索引のコピーを作る間だけロックを持つ。indexDirty (未保存の変更があるか) も同じロックの中で false へ戻す。ロックの外で戻すと、コピー後・書き込み前に起きた変更の印を消してしまい、その変更が保存されないままになる。
        std::lock_guard lock(Db().mutex);
        if (!Db().initialized) {
            return;
        }
        projectRoot = ProjectRootLocked();
        if (projectRoot.empty()) {
            return;
        }

        const std::string rootKey = util::StringUtils::ToLowerCopy(projectRoot);
        entries.reserve(Db().guidToPath.size());
        for (const auto& [guid, absPath] : Db().guidToPath) {
            std::string relative = absPath;
            if (relative.size() > rootKey.size()
                && util::StringUtils::ToLowerCopy(relative.substr(0, rootKey.size())) == rootKey) {
                relative = relative.substr(rootKey.size());
            }
            entries.emplace_back(guid, std::move(relative));
        }
        Db().indexDirty = false;
    }

    // パス順に並べる。関連するアセットが固まって読めるうえ、書き出すたびに
    // 行が入れ替わらないので差分としても意味を持つ。
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return a.second < b.second; });

    std::ostringstream out;
    out << "# Auto-generated: rewritten every time AssetDatabase updates the index. Manual edits are not read back.\n"
           "# guid -> project-relative path. Entries under Library/Baked are import outputs,\n"
           "# and their guids are derived by DeriveGuid from the source GUID + sub-key, so they are not stored in this file.\n"
           "# Looking a guid up here resolves it even when the editor is not running.\n\n";
    out << "count = " << entries.size() << "\n\n[guids]\n";
    for (const auto& [guid, relative] : entries) {
        out << TomlQuote(guid) << " = " << TomlQuote(relative) << "\n";
    }

    const std::string path = projectRoot + "Library/AssetIndex.toml";
    util::dir_util::EnsureDirectory(projectRoot + "Library");
    // 一時ファイルへ書いてから置き換える。書き込みの途中で落ちても、Editor を起動していない側が読む AssetIndex.toml が半端な内容にならない。
    if (!util::file_io::WriteTextAtomic(path, out.str()))
        FBZZ_LOG_WARN("AssetDatabase: index write failed [%s]", path.c_str());
}

void AssetDatabase::FlushIndexFile()
{
    // 未保存の変更があるときだけ保存する。呼ばれるスレッド: 任意。
    // 「変更があるか」の確認と、保存そのものを別々のロックにしている (SaveIndexFile が自分でロックを取るため)。確認と保存の間に別のスレッドが保存しても、余分に 1 回保存するだけで害は無い。
    {
        std::lock_guard lock(Db().mutex);
        if (!Db().indexDirty || !Db().initialized) {
            return;
        }
    }
    SaveIndexFile();
}

}
