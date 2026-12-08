/// @file    ImportRecord.cpp
/// @brief   原本のインポート済み判定と、インポート記録 (.meta の [cache]) の鮮度判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Import/ImportRecord.hpp>
#include <Editor/Import/Fbx/FbxImportTool.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/Settings/ImportCacheStore.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <cstdint>
#include <filesystem>
#include <system_error>

namespace fbzz::editor::importrecord {

namespace {

std::filesystem::path GetExistingImportedModelPath(const std::filesystem::path& sourcePath)
{
    const std::string stem = util::FileSystem::PathToUtf8(sourcePath.stem());

    // 論理パッケージパスからの逆引きは FBX を仮定するため、原本 GUID からインポータと同じ保存先を引く。
    const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(
        util::FileSystem::PathToUtf8(sourcePath));
    const std::string projectRoot = asset::AssetDatabase::ProjectRoot();
    if (guid.empty() || projectRoot.empty()) {
        return {};
    }
    const std::string resolved = projectRoot + "Library/Baked/" + guid + "/" + stem + asset::FZASSET_EXTENSION;
    if (util::FileSystem::Exists(resolved)) {
        return util::FileSystem::PathFromUtf8(resolved);
    }

    return {};
}

/// @brief 旧形式 (パス + サイズ + 更新時刻) の記録を、中身のハッシュを持つ新形式へ書き換える。
/// @pre 呼び出し側が «旧形式のまま一致している = 中身は変わっていない» と確認済みであること。
/// @note 生成物は既に揃っているため焼き直さない。ここで再インポートを走らせると、形式を新しくするためだけに全 FBX を焼き直すことになる。
void MigrateImportRecord(const std::string& absPath, const FbxImportOptions& options,
                         uint64_t size, int64_t mtime, bool haveStamp)
{
    const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(absPath);
    if (guid.empty()) {
        return;
    }

    ImportCacheStore::Entry entry;
    entry.contentHash  = FbxMetaSerializer::SourceContentHash(absPath);
    entry.settingsHash = FbxMetaSerializer::SettingsHash(options);
    if (haveStamp) {
        entry.size  = size;
        entry.mtime = mtime;
    }
    if (entry.contentHash.empty()) {
        return;
    }
    (void)ImportCacheStore::Save(guid, entry);
}

} // namespace

bool IsOutdated(const std::string& absPath, ImportRecordUpdate& recordUpdate)
{
    namespace fs = std::filesystem;
    recordUpdate = ImportRecordUpdate::None;
    const fs::path p = util::FileSystem::PathFromUtf8(absPath);
    const std::string ext = util::StringUtils::ToLower(util::FileSystem::GetExtension(absPath));

    if (asset::IsImportableImageKind(asset::ClassifyAssetExtension(ext))) {
        const fs::path texFile = util::FileSystem::PathFromUtf8(asset::MetaSidecarPath(absPath));
        if (!util::FileSystem::Exists(texFile)) {
            return false;
        }
        std::error_code ec;
        const auto srcTime = fs::last_write_time(p,       ec);
        if (ec) {
            return false;
        }
        const auto texTime = fs::last_write_time(texFile, ec);
        if (ec) {
            return false;
        }
        return srcTime > texTime;
    }

    const fs::path modelFile = GetExistingImportedModelPath(p);
    if (modelFile.empty()) {
        return false;
    }

    // インポータ自体が更新されていたら、原本が変わっていなくても作り直す。原本と設定だけを見ていると、インポータのコードを直しても «どちらも変わっていない» ので古い生成物が使われ続ける (詳細は FbxMetaSerializer::kModelImporterVersion のコメント)。
    if (FbxMetaSerializer::LoadImporterVersion(absPath)
        < FbxMetaSerializer::kModelImporterVersion) {
        return true;
    }

    // 前回 import 成功時の記録 (ImportCacheStore) と突き合わせる。見るのは「設定が変わったか」と「原本の中身が変わったか」の 2 つだけ。
    // mtime は判定材料にしない。mtime が答えるのは «触られたか» であって «変わったか» ではなく、git pull・clone・コピーは中身を変えずに mtime を動かすため材料にすると全 FBX の焼き直しが走る。import 直後は必ず生成物より .meta が新しくなるため «原本より生成物が古い» という比較も成立しない (以前これで永久に再インポート対象だった)。
    // そこで mtime とサイズは «中身を読まずに変わっていないと言い切る» 目印としてだけ使い、どちらかが動いていたら原本を読み中身のハッシュで最終判断する。Inspector やテキストエディタで .meta の import 設定を触った場合は settings_hash が動くため、同じ 1 本の判定で拾える。
    const FbxMetaSerializer::CacheInfo cache = FbxMetaSerializer::LoadCacheInfo(absPath);
    const bool haveRecord =
        (!cache.contentHash.empty() || !cache.legacyStamp.empty()) && !cache.settingsHash.empty();
    if (haveRecord) {
        FbxImportOptions options{};
        (void)FbxMetaSerializer::LoadOptions(absPath, options);
        if (cache.settingsHash != FbxMetaSerializer::SettingsHash(options)) {
            return true;
        }

        uint64_t size = 0;
        int64_t  mtime = 0;
        const bool haveStamp = FbxMetaSerializer::SourceStamp(absPath, size, mtime);

        // 旧形式 (パス + サイズ + 更新時刻) しか無い記録は、その形式のまま突き合わせる。 一致していれば中身も変わっていないので、焼き直さずに新形式へ書き換えるだけにする。
        if (cache.contentHash.empty()) {
            if (cache.legacyStamp != FbxMetaSerializer::LegacyStampHash(absPath)) {
                return true;
            }
            recordUpdate = ImportRecordUpdate::WriteRecord;
            return false;
        }

        // 原本を stat できない。触らない方が安全
        if (!haveStamp) {
            return false;
        }

        // サイズが違えば中身が違う。読むまでもない。
        if (cache.size != 0 && cache.size != size) {
            return true;
        }
        // サイズも更新時刻も前回のままなら、触られてすらいない。ここが通常の経路。
        if (cache.size == size && cache.mtime == mtime) {
            return false;
        }

        // 触られてはいるが中身は同じかもしれない。ここで初めて原本を読む。 (git pull / clone / コピーはどれも中身を変えずに更新時刻を動かす)
        if (cache.contentHash == FbxMetaSerializer::SourceContentHash(absPath)) {
            // 次回から上の «更新時刻が同じ» で抜けられるよう、目印だけ今の値にする (反映は呼び出し側)。
            recordUpdate = ImportRecordUpdate::RefreshStamp;
            return false;
        }
        return true;
    }

    // fingerprint が未記録のケース (Library を消した / 記録が失われた) は mtime へ落とす。
    std::error_code ec;
    const auto srcTime   = fs::last_write_time(p,         ec);
    if (ec) {
        return false;
    }
    const auto assetTime = fs::last_write_time(modelFile,  ec);
    if (ec) {
        return false;
    }
    if (srcTime > assetTime) {
        return true;
    }

    // 生成物の方が新しい = 今の原本から焼かれたもの、と見なせるので記録を作るよう呼び出し側へ伝える。作らないと «記録が無いから mtime を見る» を毎回繰り返しこの経路から永久に抜けられず、mtime は触っただけで動くので git pull のたびに焼き直しが走り続ける。原本を 1 度読む代わりに、以降は «中身が変わったか» で判定できるようになる。
    recordUpdate = ImportRecordUpdate::WriteRecord;
    return false;
}

void ApplyImportRecordUpdate(const std::string& absPath, ImportRecordUpdate update)
{
    if (update == ImportRecordUpdate::None) {
        return;
    }

    uint64_t size = 0;
    int64_t  mtime = 0;
    const bool haveStamp = FbxMetaSerializer::SourceStamp(absPath, size, mtime);
    if (update == ImportRecordUpdate::RefreshStamp) {
        if (!haveStamp) {
            return;
        }
        const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(absPath);
        if (!guid.empty()) {
            ImportCacheStore::RefreshStamp(guid, size, mtime);
        }
        return;
    }

    FbxImportOptions options{};
    (void)FbxMetaSerializer::LoadOptions(absPath, options);
    MigrateImportRecord(absPath, options, size, mtime, haveStamp);
}

bool IsAlreadyImported(const std::string& absPath)
{
    namespace fs = std::filesystem;
    const fs::path p = util::FileSystem::PathFromUtf8(absPath);
    const std::string ext = util::StringUtils::ToLower(util::FileSystem::GetExtension(absPath));
    if (asset::IsImportableImageKind(asset::ClassifyAssetExtension(ext))) {
        return util::FileSystem::Exists(util::FileSystem::PathFromUtf8(asset::MetaSidecarPath(absPath)));
    }

    return !GetExistingImportedModelPath(p).empty();
}

} // namespace fbzz::editor::importrecord
