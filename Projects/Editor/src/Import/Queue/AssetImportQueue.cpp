/// @file    AssetImportQueue.cpp
/// @brief   Asset Browser のモデル・テクスチャ取り込みの待ち行列と、モデルのバックグラウンドインポート。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Import/Queue/AssetImportQueue.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/ImportRecord.hpp>
#include <Editor/Import/ModelImport.hpp>
#include <Editor/UI/EditorTaskOverlay.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <algorithm>
#include <cstring>
#include <utility>

namespace fbzz::editor {

bool IsExcludedFromAutoImport(const std::string& absPath)
{
    const std::string stem = util::StringUtils::ToLower(
        util::path_util::ToUtf8(util::path_util::FromUtf8(absPath).stem()));
    static constexpr const char* kExcludeSuffixes[] = {
        "_backup", "_old", "_wip", "_ref", "_tmp", "_test", "_unused", "_bak"
    };
    for (const auto* suffix : kExcludeSuffixes) {
        const size_t suffixLength = std::strlen(suffix);
        if (stem.size() >= suffixLength && stem.compare(stem.size() - suffixLength, suffixLength, suffix) == 0) {
            return true;
        }
    }
    return false;
}

AssetImportQueue::~AssetImportQueue()
{
    // ~AssetImportQueue: メインスレッドで呼ばれる。バッチの途中 (ワーカーが走っている最中) に破棄されても、ワーカーが破棄済みのメンバーを触らないようにする。
    // ワーカーのラムダは this を捕捉し、m_statusMutex・m_statusText・m_completedPaths・m_done・m_threadDone を触る。これらはこのデストラクターの後 (メンバーの破棄) に壊れるので、先にワーカーの完了を待つ。
    // m_future は TaskSystem::Submit が返した future (valid) なので wait() でワーカーの終了まで眠る。メインしか m_future を触らないため、ロックは要らない。
    // 待つのは、実行中の 1 バッチだけ (実行待ち m_pending はワーカーへ渡っていないので捨てるだけ)。ワーカーは 1 件ずつ変換するので、待ち時間は残りの変換 1 件分から数件分になる。
    if (m_future.valid()) {
        m_future.wait();
        // 進捗オーバーレイを閉じる。Update が回収する前に破棄されると、Begin したままオーバーレイが残る。
        EditorTaskOverlay::End();
    }
}

bool AssetImportQueue::IsQueuedAnywhere(const std::string& absPath) const
{
    for (const PendingModelImport& pending : m_pending) {
        if (pending.path == absPath) {
            return true;
        }
    }
    for (const std::string& path : m_modelConfirm.paths) {
        if (path == absPath) {
            return true;
        }
    }
    for (const std::string& path : m_textureConfirm.paths) {
        if (path == absPath) {
            return true;
        }
    }
    return false;
}

bool AssetImportQueue::QueueNewSource(const std::string& absPath)
{
    const std::string ext = util::StringUtils::ToLower(util::path_util::GetExtension(absPath));
    const asset::AssetKind kind = asset::ClassifyAssetExtension(ext);
    const bool isModelSource = kind == asset::AssetKind::Model;
    const bool isTextureSource = asset::IsImportableImageKind(kind);
    if (!isModelSource && !isTextureSource) {
        return false;
    }
    if (importrecord::IsAlreadyImported(absPath)) {
        return false;
    }
    if (IsExcludedFromAutoImport(absPath)) {
        return false;
    }
    if (IsQueuedAnywhere(absPath)) {
        return false;
    }

    // ウォッチャー経由の新規ファイルは種類別の確認キューへ積む。FBX は変換ジョブ、テクスチャは .meta サイドカー保存で責務が違う。
    if (isTextureSource) {
        m_textureConfirm.paths.push_back(absPath);
    } else {
        m_modelConfirm.paths.push_back(absPath);
    }
    return true;
}

void AssetImportQueue::ScanAndQueueUnimported(const std::string& dirAbsPath)
{
    // ここで m_inFlightSources は空にしない。この集合は「キュー投入済み / 焼き直し中の印」で、
    // マウント追加でも呼ばれるため、走行中のバッチの印まで消すと同じ原本を二重に積んでしまう。
    for (const auto& path : util::dir_util::ListFilesRecursive(util::path_util::FromUtf8(dirAbsPath))) {
        const std::string absPath = util::path_util::ToUtf8(path);
        const std::string ext = util::StringUtils::ToLower(util::path_util::GetExtension(absPath));
        const asset::AssetKind kind = asset::ClassifyAssetExtension(ext);
        if (kind != asset::AssetKind::Model && !asset::IsImportableImageKind(kind)) {
            continue;
        }
        if (IsExcludedFromAutoImport(absPath)) {
            continue;
        }

        if (importrecord::IsAlreadyImported(absPath)) {
            // インポータ版更新や原本更新で既存モデルが古くなった場合は、ユーザー確認を挟まず保存済み設定のまま再インポートする。
            // targetPath のような派生データの修正を、全 FBX 手動操作へしないため。
            QueueAutomaticReimport(absPath);
            continue;
        }

        if (IsQueuedAnywhere(absPath)) {
            continue;
        }

        // ウォッチャー経由と同じ経路へ積む → 必ず種類別 Import Settings を経由してインポート
        if (asset::IsImportableImageKind(kind)) {
            m_textureConfirm.paths.push_back(absPath);
        } else {
            m_modelConfirm.paths.push_back(absPath);
        }
    }
}

void AssetImportQueue::QueueAutomaticReimport(const std::string& absPath)
{
    const std::string ext = util::StringUtils::ToLower(util::path_util::GetExtension(absPath));
    if (asset::ClassifyAssetExtension(ext) != asset::AssetKind::Model || IsExcludedFromAutoImport(absPath) ||
        !importrecord::IsAlreadyImported(absPath)) {
        return;
    }
    importrecord::ImportRecordUpdate recordUpdate = importrecord::ImportRecordUpdate::None;
    const bool outdated = importrecord::IsOutdated(absPath, recordUpdate);
    importrecord::ApplyImportRecordUpdate(absPath, recordUpdate);
    if (!outdated) {
        return;
    }
    (void)RequestReimportWithSavedSettings(absPath);
}

bool AssetImportQueue::RequestReimportWithSavedSettings(const std::string& absPath)
{
    // 既にキュー投入済み、または焼き直し中なら二重に積まない。実行待ちだけでは足りない。
    // インポート開始時に実行待ちはワーカースレッドへ move されて空になるため走行中の重複判定に使えず、
    // 完了時に取り除かれる m_inFlightSources を「処理中」の印として兼用する。
    if (!m_inFlightSources.insert(absPath).second) {
        return false;
    }

    // 元の .meta に保存された選択メッシュ・クリップ範囲を維持し、インポータ更新だけを適用する。
    // 設定が壊れている場合は既定値で復旧する。
    FbxImportOptions options{};
    (void)FbxMetaSerializer::LoadOptions(absPath, options);
    m_pending.push_back({ absPath, std::move(options) });
    m_startRequested = true;
    return true;
}

void AssetImportQueue::NotifyAssetTouched(const std::string& absPath, std::chrono::steady_clock::time_point now)
{
    std::string source = absPath;

    // `<原本>.meta` への変更は原本の import 設定変更。原本側へ読み替えて判定に回す。
    // Inspector の Import Settings もテキストエディタでの直接編集も、最終的に書き換わるのは .meta だけで、
    // ここを拾わないと「設定を変えたのに生成物が変わらない」ので結局 Reimport を手で押す運用に戻ってしまう。
    const std::string ext = util::StringUtils::ToLower(util::path_util::GetExtension(source));
    if (asset::ClassifyAssetExtension(ext) == asset::AssetKind::Meta) {
        source = source.substr(0, source.size() - 5);
    }

    const std::string sourceExt = util::StringUtils::ToLower(util::path_util::GetExtension(source));
    if (asset::ClassifyAssetExtension(sourceExt) != asset::AssetKind::Model) {
        return;
    }
    if (IsExcludedFromAutoImport(source)) {
        return;
    }
    // まだ一度も import していない原本は「新規」であり、設定を確認させる経路が別にある。
    if (!importrecord::IsAlreadyImported(source)) {
        return;
    }

    ScheduleReimport(source, now);
}

void AssetImportQueue::ScheduleReimport(const std::string& source, std::chrono::steady_clock::time_point now)
{
    m_scheduledReimports[source] = now;
}

std::vector<std::string> AssetImportQueue::TakeDueReimports(std::chrono::steady_clock::time_point now)
{
    std::vector<std::pair<std::chrono::steady_clock::time_point, std::string>> due;
    for (auto it = m_scheduledReimports.begin(); it != m_scheduledReimports.end();) {
        if (now - it->second < QUIET_TIME) {
            ++it;
            continue;
        }
        due.emplace_back(it->second, it->first);
        it = m_scheduledReimports.erase(it);
    }

    // 古い通知から順に流す。同じ時刻ならパスの辞書順にして、実行順が環境でぶれないようにする。
    std::sort(due.begin(), due.end());
    std::vector<std::string> paths;
    paths.reserve(due.size());
    for (auto& entry : due) {
        paths.push_back(std::move(entry.second));
    }
    return paths;
}

void AssetImportQueue::FlushScheduledReimports(std::chrono::steady_clock::time_point now)
{
    if (m_scheduledReimports.empty()) {
        return;
    }
    for (const std::string& path : TakeDueReimports(now)) {
        // 待っている間に消された / 別名になったファイルは黙って落とす。
        if (!util::file_io::Exists(util::path_util::FromUtf8(path))) {
            continue;
        }
        // 実際に作り直しが要るかは QueueAutomaticReimport の IsOutdated が決める。
        // 保存し直しただけで中身が同じなら source_hash が変わるので焼き直す。
        QueueAutomaticReimport(path);
    }
}

void AssetImportQueue::Enqueue(std::string path, FbxImportOptions options)
{
    m_pending.push_back({ std::move(path), std::move(options) });
}

void AssetImportQueue::EnqueueOrUpdate(const std::string& path, const FbxImportOptions& options)
{
    for (PendingModelImport& pending : m_pending) {
        if (pending.path == path) {
            pending.options = options;
            return;
        }
    }
    m_pending.push_back({ path, options });
}

void AssetImportQueue::ForgetQueuedWork()
{
    m_pending.clear();
    // 旧プロジェクトのパスを持ち越さない。監視先が変わった時点で待機中の候補は無効。
    m_scheduledReimports.clear();
}

ImportBatchResult AssetImportQueue::Update()
{
    // Update: 描画スレッド (メインスレッド) で毎フレーム呼ばれる。ワーカー (TaskSystem のスレッド) が進めているインポートの完了を回収するか、進捗を UI に出すか、新しいバッチを始める。
    // ワーカーと共有するのは m_isImporting・m_done・m_total・m_threadDone (atomic)、m_statusText・m_completedPaths (m_statusMutex で保護) だけ。
    // m_pending・m_inFlightSources・m_batchSources などのキュー類はメインスレッドだけが触るので、ロックは要らない。
    ImportBatchResult result;

    // ワーカーが最後に立てる m_threadDone が true なら、バッチは終わっている。ここから先はワーカーが共有状態を変更しないので、安全に回収できる。
    // (データ競合とは、2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込みである状態のこと。C++ では未定義動作になる。)
    // スレッド完了チェック
    if (m_threadDone.load()) {
        m_threadDone.store(false);
        m_isImporting.store(false);
        // future を手放す。TaskSystem の future は破棄しても待たない。ワーカーは m_threadDone を立てた直後に戻るだけなので、取り残しは無い。
        m_future = {};
        EditorTaskOverlay::End();
        asset::AssetManager::FlushFailed();
        {
            std::lock_guard<std::mutex> lock(m_statusMutex);
            // 完了パスはワーカーが push_back する配列なので、ロックの中で swap だけして、すぐ手放す。ロックを持ったままモデルの Unload (重い処理) をしない。
            result.completed.swap(m_completedPaths);
        }
        for (const std::string& path : result.completed) {
            asset::AssetManager::Unload<asset::ModelAsset>(path);
        }

        // m_inFlightSources はメインスレッドだけの集合なので、ここで外してよい。ワーカーは触らない。
        // 成否にかかわらず「処理中」の印を外す。失敗したものを外さないと、原本を直して保存し直しても
        // 処理中と見なされ、二度と再試行されない。失敗した原本は .meta の fingerprint が更新されていないので、
        // 次に触られた時点で改めて再インポート候補になる。
        for (const std::string& path : m_batchSources) {
            m_inFlightSources.erase(path);
        }
        result.attempted = m_batchSources.size();
        m_batchSources.clear();
        result.finished = true;
        return result;
    }

    // ワーカーが動いている間は、atomic の m_done / m_total から進捗を計算する。多少古い値を読んでも次のフレームで追いつくだけで、表示以外に使わない。
    // インポート中: 毎フレーム進捗をオーバーレイに反映
    if (m_isImporting.load()) {
        const size_t total = m_total.load();
        if (total > 0) {
            EditorTaskOverlay::SetProgress(static_cast<float>(m_done.load()) / static_cast<float>(total));
        }
        {
            // ワーカーが m_statusText を書き換える最中に c_str() を渡すと、解放済みの文字列を読みかねない。コピー先の UI 呼び出しが終わるまでロックを持つ。
            std::lock_guard<std::mutex> lock(m_statusMutex);
            EditorTaskOverlay::SetStatus(m_statusText.c_str());
        }
        return result;
    }

    // インポート開始
    if (!m_startRequested || m_pending.empty()) {
        m_startRequested = false;
        return result;
    }
    m_startRequested = false;
    StartBatch();
    return result;
}

void AssetImportQueue::StartBatch()
{
    // StartBatch: メインスレッドから呼ばれ、実行待ち (m_pending) を 1 本のワーカーへ丸ごと渡してバッチを開始する。
    // ワーカーはバッチ内の原本を順に 1 件ずつ変換する (1 本のスレッドで直列に処理する)。
    // スレッドの寿命: TaskSystem のワーカーが実行し、終了を m_threadDone で通知する。メインは Update で回収する。キュー本体 (this) がバッチの間に破棄されても、デストラクターが m_future で完了を待つ。
    const size_t total = m_pending.size();
    // ワーカーを起動する前に、共有する数値を全部初期化する。起動後に書くと、ワーカーの更新と上書きし合う。
    m_total.store(total);
    m_done.store(0);
    m_isImporting.store(true);
    m_threadDone.store(false);
    {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_completedPaths.clear();
    }
    // インポートは数秒かかるためメインスレッドをブロックすると EditorTaskOverlay が一切描画されない。
    // スレッドに移すことで毎フレーム進捗オーバーレイを更新できる。
    EditorTaskOverlay::Begin("Importing Assets");
    EditorTaskOverlay::SetProgress(0.0f);

    // 実行待ちの所有権をワーカー用の配列へ移す。以降、この配列に触るのはワーカーだけで (メインは触らない)、m_pending は空になる。
    // こうしておくと、ワーカー実行中にメインが m_pending へ新しい要求を積んでも、ワーカーの処理と競合しない。
    auto imports = std::move(m_pending);
    // move 後の状態に依存しない (以降このフレームでも積まれ得る)
    m_pending.clear();

    // このバッチで焼く原本を控える。完了時にここを見て「処理中」の印を外す。
    m_batchSources.clear();
    m_batchSources.reserve(imports.size());
    for (const PendingModelImport& pending : imports) {
        m_batchSources.push_back(pending.path);
    }

    // ラムダは imports を move で受け取り (所有権はワーカーへ)、this でキューの atomic と mutex を共有する。
    m_future = fbzz::TaskSystem::Submit([this, imports = std::move(imports)]() mutable {
        for (const PendingModelImport& pending : imports) {
            {
                std::lock_guard<std::mutex> lock(m_statusMutex);
                // UI が読む表示文字列を、ロックの中で更新する。
                m_statusText = util::path_util::GetFilename(pending.path);
            }

            // 重い変換はロックの外で呼ぶ。ImportModelSource の中に、変換同士・設定保存との排他がある (ModelImport.cpp)。
            const ModelImportResult importResult = ImportModelSource(pending.path, pending.options);
            if (importResult.imported) {
                if (!importResult.optionsSaved || !importResult.cacheSaved) {
                    FBZZ_LOG_WARN("AssetBrowser: imported model metadata could not be saved [%s]", pending.path.c_str());
                }
                std::lock_guard<std::mutex> lock(m_statusMutex);
                m_completedPaths.push_back(pending.path);
            }
            // 1 件終わるごとに完了数を進める。fetch_add は読み出しと加算を不可分に行うので、他のスレッドが読んでも壊れない。
            m_done.fetch_add(1);
        }
        // ワーカーの最後に立てる。メインはこれを見てバッチ完了とみなし、m_completedPaths を回収する。これより後にワーカーが共有状態へ書き込むことは無い。
        m_threadDone.store(true);
    });
}

} // namespace fbzz::editor
