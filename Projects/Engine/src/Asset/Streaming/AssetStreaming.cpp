/// @file    AssetStreaming.cpp
/// @brief   要求台帳・完了キュー・フレーム境界での公開。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fbzz::asset {

namespace {

/// @brief ワーカーからメインスレッドへ返す 1 件。照合用の世代を投入時の値のまま持つ。
struct Completion {
    std::uint64_t     entryId = 0; ///< 対象のエントリー ID。
    std::uint64_t     attempt = 0; ///< 投入時のエントリーの試行番号。キャンセル後の古い結果の判定に使う。
    std::uint64_t     epoch = 0; ///< 投入時の世代。
    std::uint32_t     revision = 0; ///< 投入時の読み直しの番号。
    AssetQuality      quality = 0; ///< デコードした品質。
    AssetDecodeResult result; ///< デコード結果。
};

/// @brief ワーカーとメインスレッドの唯一の共有物。
/// @note 長さはジョブ枠 (maxJobsInFlight) で抑えるので、ワーカーが push で待つことは無い。
///       終了時に join できなくなる «満杯のキューへ詰まったワーカー» を作らないため。
struct CompletionQueue {
    std::mutex              mutex; ///< items を守るミューテックス。ワーカーの push_back (結果を積む) と、メインスレッドの swap (まとめて取り出す) が同じロックを取る。守らないと、vector の拡張中に別スレッドが読み書きして壊れる (データ競合)。
    std::vector<Completion> items; ///< ワーカーが積んだ完了結果。mutex を取って触る。メインスレッドの Pump が swap で丸ごと取り出し、以降の処理はロックの外で行う。
};

/// @note 解放を断られたアセットを試し直すまでの Pump 数。
constexpr std::uint64_t kEvictionRetryPumps = 120;

/// @note 待ちが要る公開を延ばす回数の上限。1 フレームに 3 回まで聞くので、描画スレッドが空かなくても 4 フレームで公開する。
constexpr std::uint32_t MAX_PUBLISH_DELAYS = 12;

enum class Phase : std::uint8_t {
    Idle, Queued, Decoding, WaitingDependencies, UploadQueued, Uploading,
};

std::string JoinKey(std::string_view typeName, std::string_view key)
{
    std::string joined;
    joined.reserve(typeName.size() + key.size() + 1);
    joined.append(typeName);
    joined.push_back('\x1f');
    joined.append(key);
    return joined;
}

/// @brief 公開済みのアセットを引く鍵。ハンドルの番号は型ごとに振られるので、型の名前と組にする。
struct HandleKey {
    std::string    typeName; ///< アセット型の名前。
    RawAssetHandle handle; ///< その型の中での番号と世代。
};

/// @brief HandleKey を引くための借り物の鍵。描画が毎フレーム何度も引くので、文字列を作らずに照合する。
struct HandleKeyView {
    std::string_view typeName; ///< アセット型の名前。
    RawAssetHandle   handle; ///< その型の中での番号と世代。
};

/// @brief 番号と世代だけからハッシュを作る。別の型と重なった分は HandleKeyEqual が型の名前で分ける。
struct HandleKeyHash {
    using is_transparent = void; ///< HandleKeyView のまま引けるようにする印。
    template<class Key>
    std::size_t operator()(const Key& key) const noexcept
    {
        return std::hash<std::uint64_t>{}((static_cast<std::uint64_t>(key.handle.gen) << 32) | key.handle.id);
    }
};

/// @brief 番号・世代・型の名前がそろって同じかを見る。
struct HandleKeyEqual {
    using is_transparent = void; ///< HandleKeyView のまま比べられるようにする印。
    template<class Left, class Right>
    bool operator()(const Left& left, const Right& right) const noexcept
    {
        return left.handle == right.handle && std::string_view(left.typeName) == std::string_view(right.typeName);
    }
};

} // namespace

struct AssetStreamer::Impl {
    struct Entry {
        std::uint64_t id = 0; ///< エントリーの ID。
        std::shared_ptr<IAssetStreamChannel> channel; ///< このエントリーの型を扱うチャンネル。
        std::string    typeName; ///< アセット型の名前。
        std::string    key; ///< 型の中でアセットを識別するキー。
        RawAssetHandle handle; ///< 公開済みのアセットを指すハンドル。

        Phase          phase = Phase::Idle; ///< 現在の処理段階。
        bool           failed = false; ///< 読み込みが失敗したか。
        bool           canceled = false; ///< キャンセル済みか。
        bool           updateFailed = false; ///< 読み直しの更新が失敗したか。
        AssetLoadError error = AssetLoadError::None; ///< 失敗の種別。
        std::string    message; ///< 失敗の説明文。

        std::vector<std::uint64_t> leaseIds; ///< このエントリーを使っている利用権の ID。
        AssetPriority  priority = AssetPriority::Background; ///< ジョブを処理する優先度。
        std::uint64_t  enqueuedPump = 0; ///< 待ち行列へ入れた Pump の番号。

        std::uint64_t  attempt = 1; ///< キャンセル後の再要求で旧ジョブの結果を拾わない。
        std::uint32_t  requestedRevision = 1; ///< これより古い読み直しの結果は公開しない。
        std::uint32_t  publishedRevision = 0; ///< 公開済みの読み直しの番号。

        std::unique_ptr<IDecodedAsset> decoded; ///< デコード済みでアップロードを待つ中間結果。
        std::uint32_t  decodedRevision = 0; ///< decoded の読み直しの番号。
        std::vector<std::uint64_t> pendingDependencyLeases; ///< 依存の読み込みを待っている利用権の ID。
        std::vector<std::uint64_t> dependencyLeases; ///< 読み込みを終えた依存の利用権の ID。

        std::unique_ptr<IAssetCandidate> candidate; ///< アップロードする候補。
        std::uint64_t  uploadToken = 0; ///< アップロードの識別トークン。
        std::uint32_t  publishDelays = 0; ///< 転送を終えた候補の公開を、待ちが要るので延ばした回数。
        renderer::ResourceEpoch candidateDeviceEpoch; ///< 候補を作った時点のデバイス世代。
        std::uint32_t  candidateRevision = 0; ///< 候補の読み直しの番号。
        AssetQuality   candidateQuality = 0; ///< 候補の品質。

        /// @name 品質と常駐
        /// @{
        /// @note 次のジョブで作る品質。公開時に residentQuality へ反映する。
        AssetQuality   requestedQuality = 0;
        AssetQuality   residentQuality = 0; ///< 公開済みの品質。
        AssetQuality   desiredQuality = 0; ///< 利用権から集約した希望品質と、その値になった Pump。ヒステリシスの起点。
        std::uint64_t  desiredSincePump = 0; ///< 利用権を集約した希望品質が最初にその値になった Pump の番号。
        std::uint64_t  residentBytes = 0; ///< 公開済み実体の GPU メモリ量 [byte]。
        std::uint64_t  releasedAtPump = 0; ///< 利用権がゼロになった Pump。LRU の順序と猶予の起点。
        std::uint64_t  evictionRefusedAtPump = 0; ///< 解放を断られた Pump。猶予の間は試し直さない。
        bool           evictionRefused = false; ///< 解放を断られているか。
        /// @}
    };

    struct Lease {
        std::uint64_t entryId = 0; ///< 利用権が参照するエントリーの ID。
        AssetPriority priority = AssetPriority::Visible; ///< 利用権が求める優先度。
        std::optional<AssetQuality> quality; ///< 利用権が求める品質。指定が無ければ集約に加えない。
        std::uint64_t ownerEntryId = 0; ///< 他のアセットの依存として台帳自身が持つ利用権。
    };

    JobExecutor executor; ///< ジョブを実行するエグゼキューター。
    Config      config; ///< 設定。
    std::shared_ptr<CompletionQueue> completions = std::make_shared<CompletionQueue>(); ///< ワーカーからの完了結果のキュー。shared_ptr にして、ジョブのラムダも 1 つずつ持つ。AssetStreamer が先に破棄されても、走っているジョブが解放済みのキューへ積まないための寿命管理。

    std::unordered_map<std::string, std::shared_ptr<IAssetStreamChannel>> channels; ///< チャンネルを型名で引く表。
    std::unordered_map<std::uint64_t, std::unique_ptr<Entry>> entries; ///< エントリーを ID で引く表。
    std::unordered_map<std::string, std::uint64_t> entryByKey; ///< エントリーを型名とキーで引く表。
    std::unordered_map<HandleKey, std::uint64_t, HandleKeyHash, HandleKeyEqual> entryByHandle; ///< エントリーを型名とハンドルで引く表。
    std::unordered_map<std::uint64_t, Lease> leases; ///< 利用権を ID で引く表。

    std::uint64_t nextEntryId = 1; ///< 次に発行するエントリー ID。
    std::uint64_t firstTransientEntryId = 0; ///< 一時実行で発行する最初の ID。追跡していない間は 0。
    std::uint64_t nextLeaseId = 1; ///< 次に発行する利用権 ID。
    std::uint64_t epoch = 1; ///< 現在の世代。メインスレッドだけが読み書きする。ジョブ投入時の値をワーカーが持ち帰り、ResetForProjectSwitch で進んだ後の古い結果を捨てる判定に使う。
    std::uint64_t pumpIndex = 0; ///< Pump を呼んだ回数。
    std::uint32_t jobsInFlight = 0; ///< ワーカーで実行中のジョブ数。メインスレッドだけが触る (投入で増やし、DrainCompletions で減らす) ので atomic ではない。
    std::uint64_t staleCompletionsDropped = 0; ///< 世代や試行が合わず捨てた完了結果の数。
    std::uint64_t syncMisses = 0; ///< 同期読み込みの要求が間に合わなかった回数。
    std::uint64_t uploadedBytesLastPump = 0; ///< 直前の Pump でアップロードしたバイト数。
    std::uint32_t uploadsThisPump = 0; ///< この Pump でアップロードした件数。
    std::uint64_t syncLoads = 0; ///< 同期読み込みを行った回数。
    std::uint64_t evictions = 0; ///< 解放した回数。
    std::uint32_t deferredPrefetches = 0; ///< 予算の都合で先送りしたプリフェッチ数。
    std::uint64_t residentBytes = 0; ///< 公開済み実体 + 保持中の CPU 成果物。Pump のたびに数え直す。
    bool          overBudget = false; ///< メモリ予算を超えているか。
    bool          overBudgetReported = false; ///< 予算超過を報告済みか。
    AssetQuality  qualityBias = 0; ///< 予算超過が続く間、全アセットの希望品質へ上乗せする段数。
    std::uint64_t qualityBiasChangedPump = 0; ///< 品質バイアスが最後に変わった Pump の番号。
    std::unordered_set<std::string> reportedSyncMisses; ///< 同期読み込みの間に合わなかった要求のうち、ログへ報告済みのキー。同じキーを繰り返し出さないための記録。

    Entry* FindEntry(std::uint64_t id)
    {
        const auto it = entries.find(id);
        return it != entries.end() ? it->second.get() : nullptr;
    }
    const Entry* FindEntry(std::uint64_t id) const
    {
        const auto it = entries.find(id);
        return it != entries.end() ? it->second.get() : nullptr;
    }
    Entry* FindByHandle(std::string_view typeName, RawAssetHandle handle)
    {
        const auto it = entryByHandle.find(HandleKeyView{ typeName, handle });
        return it != entryByHandle.end() ? FindEntry(it->second) : nullptr;
    }
    const Entry* FindByHandle(std::string_view typeName, RawAssetHandle handle) const
    {
        const auto it = entryByHandle.find(HandleKeyView{ typeName, handle });
        return it != entryByHandle.end() ? FindEntry(it->second) : nullptr;
    }
    Entry* FindByKey(std::string_view typeName, const std::string& key)
    {
        const auto it = entryByKey.find(JoinKey(typeName, key));
        return it != entryByKey.end() ? FindEntry(it->second) : nullptr;
    }

    [[nodiscard]] static bool IsPublished(const Entry& entry) { return entry.publishedRevision != 0; }

    [[nodiscard]] static AssetLoadState StateOf(const Entry& entry)
    {
        if (IsPublished(entry)) {
            return AssetLoadState::Ready;
        }
        if (entry.failed) {
            return AssetLoadState::Failed;
        }
        if (entry.canceled) {
            return AssetLoadState::Canceled;
        }
        switch (entry.phase) {
        case Phase::Queued:
            return AssetLoadState::Queued;
        case Phase::Decoding:
            return AssetLoadState::Decoding;
        case Phase::WaitingDependencies:
            return AssetLoadState::WaitingDependencies;
        case Phase::UploadQueued:
            return AssetLoadState::UploadQueued;
        case Phase::Uploading:
            return AssetLoadState::Uploading;
        case Phase::Idle:
            break;
        }
        return AssetLoadState::Queued;
    }

    /// @brief 利用権から優先度と希望品質を集約する。どちらも «最も要求の強い 1 件» に合わせる。
    void RecomputePriority(Entry& entry)
    {
        AssetPriority best = AssetPriority::Background;
        std::optional<AssetQuality> quality;
        for (const std::uint64_t leaseId : entry.leaseIds) {
            const auto it = leases.find(leaseId);
            if (it == leases.end()) {
                continue;
            }
            if (it->second.priority < best) {
                best = it->second.priority;
            }
            const auto requested = it->second.quality;
            if (requested && (!quality || *requested < *quality)) {
                quality = requested;
            }
        }
        entry.priority = best;
        // 保持だけの利用権しかなければ、直前の希望品質 (初回は 0) を使う。
        if (quality && *quality != entry.desiredQuality) {
            entry.desiredQuality = *quality;
            entry.desiredSincePump = pumpIndex;
        }
    }

    /// @brief 予算による上乗せを足し、経路の最低品質で止めた実効の希望品質。
    [[nodiscard]] AssetQuality EffectiveQuality(const Entry& entry) const
    {
        if (!entry.channel->SupportsQuality()) {
            return 0;
        }
        const unsigned biased = static_cast<unsigned>(entry.desiredQuality) + qualityBias;
        return static_cast<AssetQuality>((std::min)(biased, static_cast<unsigned>(entry.channel->LowestQuality())));
    }

    /// @brief 公開済み実体の常駐バイト数。非同期で作ったものは台帳が数え、同期で入ったものは経路に見積もらせる。
    [[nodiscard]] std::uint64_t MeasureResident(const Entry& entry) const
    {
        if (entry.residentBytes != 0) {
            return entry.residentBytes;
        }
        return entry.channel->EstimateResidentBytes(entry.handle);
    }

    [[nodiscard]] AssetLoadStatus MakeStatus(const Entry* entry) const
    {
        AssetLoadStatus status;
        if (!entry) {
            return status;
        }
        status.state = StateOf(*entry);
        status.error = entry->error;
        status.publishedRevision = entry->publishedRevision;
        status.updateFailed = entry->updateFailed;
        status.residentQuality = entry->residentQuality;
        status.desiredQuality = EffectiveQuality(*entry);
        status.residentBytes = IsPublished(*entry) ? MeasureResident(*entry) : 0;
        status.message = entry->message;
        return status;
    }

    void Enqueue(Entry& entry)
    {
        entry.phase = Phase::Queued;
        entry.enqueuedPump = pumpIndex;
    }

    void DiscardCandidate(Entry& entry)
    {
        if (!entry.candidate) {
            return;
        }
        const bool deviceValid = entry.channel->DeviceEpoch() == entry.candidateDeviceEpoch;
        entry.channel->Discard(*entry.candidate, deviceValid);
        entry.candidate.reset();
        entry.uploadToken = 0;
    }

    void ReleaseLeaseList(std::vector<std::uint64_t>& list)
    {
        // 依存の解放が連鎖してこの Entry 自身を消すことは無い (親が依存を持つ向きしか無い) が、
        //       Release 中に list が書き換わらないよう先に取り出す。
        std::vector<std::uint64_t> taken;
        taken.swap(list);
        for (const std::uint64_t leaseId : taken) {
            ReleaseLease(leaseId);
        }
    }

    /// @brief 公開前の作業をすべて捨てる。実行中ジョブの結果は attempt の不一致で棄却される。
    void AbandonWork(Entry& entry)
    {
        // 進行中の読み込みを諦める。呼ばれるスレッド: メインスレッド。
        // attempt を進めるのが要点。ワーカーはジョブ投入時の attempt を持って戻るので、ここで進めておくと、すでに走っているジョブの結果は DrainCompletions で不一致になり捨てられる。ワーカーを止められなくても、結果が誤って使われることは無い。
        ++entry.attempt;
        entry.phase = Phase::Idle;
        entry.decoded.reset();
        entry.decodedRevision = 0;
        DiscardCandidate(entry);
        ReleaseLeaseList(entry.pendingDependencyLeases);
    }

    void Fail(Entry& entry, AssetLoadError error, std::string message)
    {
        if (IsPublished(entry)) {
            // 公開中の実体は残す。更新失敗だけを記録する。
            entry.updateFailed = true;
            entry.message = std::move(message);
            entry.phase = Phase::Idle;
            entry.decoded.reset();
            DiscardCandidate(entry);
            ReleaseLeaseList(entry.pendingDependencyLeases);
            return;
        }
        AbandonWork(entry);
        entry.failed = true;
        entry.error = error;
        entry.message = std::move(message);
    }

    void ReleaseLease(std::uint64_t leaseId)
    {
        const auto leaseIt = leases.find(leaseId);
        if (leaseIt == leases.end()) {
            return;
        }
        const std::uint64_t entryId = leaseIt->second.entryId;
        leases.erase(leaseIt);

        Entry* entry = FindEntry(entryId);
        if (!entry) {
            return;
        }
        entry->leaseIds.erase(std::remove(entry->leaseIds.begin(), entry->leaseIds.end(), leaseId),
                              entry->leaseIds.end());
        RecomputePriority(*entry);
        if (!entry->leaseIds.empty()) {
            return;
        }
        // 公開済みは猶予の後に LRU で解放する (EvictUnused)。ここでは起点だけ記録する。
        if (IsPublished(*entry)) {
            entry->releasedAtPump = pumpIndex;
            entry->evictionRefused = false;
            return;
        }
        // 失敗した要求はスロットごと残す。返すと解放→再要求のたびに投入し直す失敗ループになる。
        //       再試行は Retry だけが行う。
        if (entry->failed) {
            return;
        }

        // 利用者が居なくなった未公開の要求は取り下げる。予約したスロットも返し、
        //       世代を進めて古いハンドルを無効にする。
        AbandonWork(*entry);
        entry->canceled = true;
        if (entry->handle.IsValid()) {
            entryByHandle.erase(HandleKey{ entry->typeName, entry->handle });
            if (entry->channel->IsLive(entry->handle)) {
                entry->channel->Free(entry->handle, entry->key);
            }
            entry->handle = {};
        }
    }

    std::uint64_t AddLease(Entry& entry, AssetPriority priority, std::optional<AssetQuality> quality,
                           std::uint64_t ownerEntryId)
    {
        const std::uint64_t leaseId = nextLeaseId++;
        leases[leaseId] = Lease{ entry.id, priority, quality, ownerEntryId };
        entry.leaseIds.push_back(leaseId);
        RecomputePriority(entry);
        return leaseId;
    }

    RawRequest Request(std::string_view typeName, const std::string& reference,
                       AssetPriority priority, std::optional<AssetQuality> quality, std::uint64_t ownerEntryId)
    {
        const auto channelIt = channels.find(std::string(typeName));
        if (channelIt == channels.end()) {
            return { 0, {}, AssetLoadError::NoChannel };
        }
        const std::shared_ptr<IAssetStreamChannel>& channel = channelIt->second;
        const std::string key = channel->MakeKey(reference);

        // 取消後に同期ロードが同じキーを埋めている場合がある。空の予約を再利用せず通常の Lookup に戻す。
        if (Entry* canceled = FindByKey(typeName, key);
            canceled && canceled->canceled && !canceled->handle.IsValid() && canceled->leaseIds.empty()) {
            DropEntry(*canceled);
        }
        if (Entry* existing = FindByKey(typeName, key)) {
            if (!existing->handle.IsValid() || !existing->channel->IsLive(existing->handle)) {
                // 取り下げでスロットを返した後の再要求。新しいスロットと新しい attempt で始め直す。
                existing->handle = existing->channel->Reserve(key);
                entryByHandle[HandleKey{ std::string(typeName), existing->handle }] = existing->id;
                existing->canceled = false;
                existing->failed = false;
                existing->error = AssetLoadError::None;
                existing->message.clear();
                ++existing->attempt;
                Enqueue(*existing);
            } else if (existing->canceled) {
                existing->canceled = false;
                ++existing->attempt;
                Enqueue(*existing);
            }
            const std::uint64_t leaseId = AddLease(*existing, priority, quality, ownerEntryId);
            if (existing->phase == Phase::Queued) {
                existing->requestedQuality = EffectiveQuality(*existing);
            }
            return { leaseId, existing->handle, AssetLoadError::None };
        }

        if (entries.size() >= config.maxEntries) {
            FBZZ_LOG_WARN("AssetStreamer: the ledger is full (maxEntries=%u). Request rejected [%s]",
                          config.maxEntries, reference.c_str());
            return { 0, {}, AssetLoadError::BudgetExceeded };
        }
        // 解放できるものを解放しても予算を超えている = 固定物だけで溢れている。無制限に確保して
        //       解決せず、新しいキーを断って呼び出し側に知らせる。
        if (overBudget) {
            return { 0, {}, AssetLoadError::BudgetExceeded };
        }

        auto entry = std::make_unique<Entry>();
        entry->id = nextEntryId++;
        entry->channel = channel;
        entry->typeName = std::string(typeName);
        entry->key = key;

        const RawAssetHandle cached = channel->Lookup(key);
        if (cached.IsValid() && channel->IsFilled(cached)) {
            // 同期 Load<T> で既に読まれている。ジョブを出さずそのまま READY にする。
            entry->handle = cached;
            entry->publishedRevision = entry->requestedRevision;
        } else {
            entry->handle = channel->Reserve(key);
            Enqueue(*entry);
        }

        Entry& stored = *entry;
        entryByKey[JoinKey(typeName, key)] = stored.id;
        entryByHandle[HandleKey{ std::string(typeName), stored.handle }] = stored.id;
        entries.emplace(stored.id, std::move(entry));
        const std::uint64_t leaseId = AddLease(stored, priority, quality, ownerEntryId);
        // 初回のロードは最初から希望品質で作る。同期で入っていた実体は最高品質として扱う。
        stored.desiredSincePump = pumpIndex;
        if (IsPublished(stored)) {
            stored.residentQuality = 0;
        }
        else {
            stored.requestedQuality = EffectiveQuality(stored);
        }
        return { leaseId, stored.handle, AssetLoadError::None };
    }

    /// @brief from から必須依存を辿って target に届くか。届いたら path に経路を残す。
    bool ReachesThroughRequiredDependencies(std::uint64_t fromId, std::uint64_t targetId,
                                            std::unordered_set<std::uint64_t>& visited,
                                            std::vector<std::string>& path) const
    {
        if (fromId == targetId) {
            return true;
        }
        if (!visited.insert(fromId).second) {
            return false;
        }
        const Entry* from = FindEntry(fromId);
        if (!from || !from->decoded) {
            return false;
        }
        for (const std::uint64_t leaseId : from->pendingDependencyLeases) {
            const auto it = leases.find(leaseId);
            if (it == leases.end()) {
                continue;
            }
            if (!IsRequiredDependency(*from, it->second.entryId)) {
                continue;
            }
            path.push_back(from->key);
            if (ReachesThroughRequiredDependencies(it->second.entryId, targetId, visited, path)) {
                return true;
            }
            path.pop_back();
        }
        return false;
    }

    [[nodiscard]] bool IsRequiredDependency(const Entry& parent, std::uint64_t dependencyEntryId) const
    {
        const Entry* dependency = FindEntry(dependencyEntryId);
        if (!dependency || !parent.decoded) {
            return false;
        }
        for (const AssetDependency& declared : parent.decoded->dependencies) {
            if (!declared.required || declared.typeName != dependency->typeName) {
                continue;
            }
            if (dependency->channel->MakeKey(declared.reference) == dependency->key) {
                return true;
            }
        }
        return false;
    }

    void AcceptDecoded(Entry& entry, std::unique_ptr<IDecodedAsset> decoded, std::uint32_t revision,
                       AssetQuality quality)
    {
        ReleaseLeaseList(entry.pendingDependencyLeases);
        entry.decoded = std::move(decoded);
        entry.decodedRevision = revision;
        entry.candidateQuality = quality;

        for (const AssetDependency& dependency : entry.decoded->dependencies) {
            const RawRequest request = Request(dependency.typeName, dependency.reference, entry.priority,
                                               dependency.quality, entry.id);
            if (request.leaseId == 0) {
                if (!dependency.required) {
                    continue;
                }
                Fail(entry, AssetLoadError::DependencyFailed,
                     "Cannot request a required dependency: " + dependency.reference);
                return;
            }
            entry.pendingDependencyLeases.push_back(request.leaseId);
        }

        // 循環はワーカー同士の待ち合わせにせず、ここで経路付きの失敗にする。
        for (const std::uint64_t leaseId : entry.pendingDependencyLeases) {
            const auto it = leases.find(leaseId);
            if (it == leases.end() || !IsRequiredDependency(entry, it->second.entryId)) {
                continue;
            }
            std::unordered_set<std::uint64_t> visited;
            std::vector<std::string> path;
            if (ReachesThroughRequiredDependencies(it->second.entryId, entry.id, visited, path)) {
                std::string message = "Required dependencies are circular: " + entry.key;
                for (const std::string& step : path) {
                    message += " -> " + step;
                }
                message += " -> " + entry.key;
                Fail(entry, AssetLoadError::DependencyCycle, std::move(message));
                return;
            }
        }
        entry.phase = Phase::WaitingDependencies;
    }

    /// @return 状態が変わったら true。
    bool ResolveDependencies(Entry& entry)
    {
        if (entry.phase != Phase::WaitingDependencies) {
            return false;
        }
        for (const std::uint64_t leaseId : entry.pendingDependencyLeases) {
            const auto it = leases.find(leaseId);
            if (it == leases.end()) {
                continue;
            }
            if (!IsRequiredDependency(entry, it->second.entryId)) {
                continue;
            }
            const Entry* dependency = FindEntry(it->second.entryId);
            if (!dependency) {
                continue;
            }
            const AssetLoadState state = StateOf(*dependency);
            if (state == AssetLoadState::Ready) {
                continue;
            }
            if (state == AssetLoadState::Failed || state == AssetLoadState::Canceled) {
                std::string message = "Failed to load a required dependency: " + dependency->key;
                if (!dependency->message.empty()) {
                    message += " (" + dependency->message + ")";
                }
                Fail(entry, AssetLoadError::DependencyFailed, std::move(message));
                return true;
            }
            return false;
        }
        entry.phase = Phase::UploadQueued;
        entry.enqueuedPump = pumpIndex;
        return true;
    }

    void DrainCompletions()
    {
        // ワーカーが積んだ完了結果をキューから取り出して、エントリーへ反映する。
        // 呼ばれるスレッド: メインスレッドのみ (Pump の先頭)。entries / epoch / jobsInFlight などはメインスレッドしか触らないので、ロックは要らない。
        // スレッドをまたぐのは completions->items だけで、ここがそれを取り出す唯一の読み取り側。
        std::vector<Completion> drained;
        {
            // ロックを取る範囲は swap の 1 行だけ。ワーカーの push_back と同じミューテックスで items を守る。
            // 取り出した後の処理 (エントリーの照合・公開) は時間がかかるので、ロックの外で行う。ロックを持ったまま処理するとワーカーが push で待たされる。
            // swap で中身を丸ごと drained へ移すので、この時点から drained はメインスレッドだけが持つ (ワーカーは空になった items へ積み続ける)。
            // ロックはこの 1 つだけで、同時に他のロックを取らないので、取る順序の決まりは無い。
            std::lock_guard lock(completions->mutex);
            drained.swap(completions->items);
        }
        for (Completion& completion : drained) {
            // 結果が 1 件戻ったので、実行中のジョブ数を 1 減らす。これで SubmitJobs が次のジョブを出せる (maxJobsInFlight が上限)。
            // 古い (捨てる) 結果でも数は減らす。ジョブそのものは走り終わっているため。
            if (jobsInFlight > 0) {
                --jobsInFlight;
            }
            Entry* entry = FindEntry(completion.entryId);
            // 受け取った時点で照合する。公開直前にも revision / deviceEpoch をもう一度見る。
            // 結果の照合。ワーカーは投入時の世代・試行番号・リビジョンを持ち帰るので、それが今の値と違えば、その間にキャンセル・再要求・プロジェクト切り替えがあった古い結果として捨てる。
            // ワーカーを途中で止める手段は無いので「走りきらせて、戻ってきた結果を無視する」方式にしている。止める方式にすると、ワーカーが使っているデータを解放する側との同期がより複雑になる。
            if (!entry || completion.epoch != epoch || completion.attempt != entry->attempt
                || completion.revision != entry->requestedRevision) {
                ++staleCompletionsDropped;
                continue;
            }
            if (!completion.result.decoded) {
                const AssetLoadError error = completion.result.error == AssetLoadError::None
                    ? AssetLoadError::DecodeFailed : completion.result.error;
                FBZZ_LOG_WARN("AssetStreamer: load failed [%s] %s", entry->key.c_str(),
                              completion.result.message.c_str());
                Fail(*entry, error, std::move(completion.result.message));
                continue;
            }
            AcceptDecoded(*entry, std::move(completion.result.decoded), completion.revision, completion.quality);
        }
    }

    void AdvanceDependencies()
    {
        // 依存の失敗は親へ、親の失敗はさらにその親へ伝わる。変化が止まるまで回す。
        bool changed = true;
        for (std::size_t guard = 0; changed && guard <= entries.size(); ++guard) {
            changed = false;
            for (auto& [id, entry] : entries) {
                changed |= ResolveDependencies(*entry);
            }
        }
    }

    std::vector<Entry*> Collect(Phase phase)
    {
        std::vector<Entry*> result;
        for (auto& [id, entry] : entries)
            if (entry->phase == phase) {
                result.push_back(entry.get());
            }
        std::sort(result.begin(), result.end(), [](const Entry* a, const Entry* b) {
            if (a->priority != b->priority) {
                return a->priority < b->priority;
            }
            if (a->enqueuedPump != b->enqueuedPump) {
                return a->enqueuedPump < b->enqueuedPump;
            }
            return a->id < b->id;
        });
        return result;
    }

    void SubmitUploads()
    {
        for (Entry* entry : Collect(Phase::UploadQueued)) {
            if (uploadsThisPump >= config.maxUploadsPerPump) {
                break;
            }
            const std::uint64_t bytes = entry->decoded ? entry->decoded->CpuBytes() : 0;
            // 1 件だけで上限を超える転送も、その Pump の最初の 1 件なら通す。
            //       通さないと永遠に投入されない。
            if (uploadsThisPump > 0 && uploadedBytesLastPump + bytes > config.maxUploadBytesPerPump) {
                break;
            }

            std::uint64_t token = 0;
            std::string error;
            std::unique_ptr<IAssetCandidate> candidate = entry->decoded
                ? entry->channel->BeginUpload(*entry->decoded, token, error) : nullptr;
            if (!candidate) {
                Fail(*entry, AssetLoadError::UploadFailed, error.empty() ? "Cannot submit the transfer." : error);
                continue;
            }
            entry->candidate = std::move(candidate);
            entry->uploadToken = token;
            entry->publishDelays = 0;
            entry->candidateDeviceEpoch = entry->channel->DeviceEpoch();
            entry->candidateRevision = entry->decodedRevision;
            entry->phase = Phase::Uploading;
            uploadedBytesLastPump += bytes;
            ++uploadsThisPump;
        }
    }

    /// @brief 預けた転送を、型ごとの経路に始めさせる。
    void SubmitQueuedUploads()
    {
        for (const auto& [typeName, channel] : channels) {
            channel->SubmitQueuedUploads();
        }
    }

    /// @brief 転送を終えた候補を公開する。
    /// @param[in] delayedOnly 前に延ばした候補だけを対象にするか。描画の直前には、更新の間に終わった他の型を割り込ませない。
    void PublishCompletedUploads(bool delayedOnly = false)
    {
        for (Entry* entry : Collect(Phase::Uploading)) {
            if (delayedOnly && entry->publishDelays == 0) {
                continue;
            }
            if (entry->channel->DeviceEpoch() != entry->candidateDeviceEpoch) {
                // デバイスが作り直された。GPU 候補は捨て、残してある CPU 成果物から転送し直す。
                DiscardCandidate(*entry);
                entry->phase = Phase::UploadQueued;
                continue;
            }
            const auto status = entry->channel->GetUploadStatus(entry->uploadToken);
            if (status == renderer::UploadStatus::FAILED) {
                Fail(*entry, AssetLoadError::UploadFailed, "The GPU transfer could not be completed.");
                continue;
            }
            if (status == renderer::UploadStatus::PENDING) {
                continue;
            }

            if (!entry->channel->IsLive(entry->handle)) {
                ++staleCompletionsDropped;
                DiscardCandidate(*entry);
                entry->phase = Phase::Idle;
                continue;
            }
            if (entry->candidateRevision != entry->requestedRevision) {
                ++staleCompletionsDropped;
                DiscardCandidate(*entry);
                entry->decoded.reset();
                Enqueue(*entry);
                continue;
            }
            // 描画スレッドの完了を待つ公開は、空くまで少し延ばす。空かない場合も、上限で待って公開する。
            if (entry->publishDelays < MAX_PUBLISH_DELAYS && !entry->channel->CanPublish(*entry->candidate)) {
                ++entry->publishDelays;
                continue;
            }
            if (!entry->channel->Publish(entry->handle, *entry->candidate)) {
                Fail(*entry, AssetLoadError::UploadFailed, "The publish target slot is invalid.");
                continue;
            }
            entry->candidate.reset();
            entry->uploadToken = 0;
            entry->publishedRevision = entry->candidateRevision;
            entry->residentQuality = entry->candidateQuality;
            entry->residentBytes = entry->decoded ? entry->decoded->CpuBytes() : 0;
            entry->updateFailed = false;
            entry->failed = false;
            entry->error = AssetLoadError::None;
            entry->message.clear();
            entry->phase = Phase::Idle;
            // CPU 成果物は公開後に手放す。依存の利用権は公開中の中身に付け替える。
            entry->decoded.reset();
            ReleaseLeaseList(entry->dependencyLeases);
            entry->dependencyLeases.swap(entry->pendingDependencyLeases);
        }
    }

    void SubmitJobs()
    {
        // 待ち行列 (Queued) のエントリーを、デコード用のジョブとしてワーカーへ投げる。
        // 呼ばれるスレッド: メインスレッドのみ (Pump の末尾)。ワーカーへ渡す物はすべてここで値として用意し (Snapshot)、ワーカー側はエントリーや台帳を一切触らない。
        // 同時に出せる数は maxJobsInFlight まで。完了キューの長さがこの数で抑えられるので、ワーカーが push で待つことは無い。
        deferredPrefetches = 0;
        for (Entry* entry : Collect(Phase::Queued)) {
            if (jobsInFlight >= config.maxJobsInFlight) {
                break;
            }
            // 予算不足の間は先読み・背景の読み込みを延期する。必須と可視は止めない。
            if (overBudget && entry->priority >= AssetPriority::Prefetch) {
                ++deferredPrefetches;
                continue;
            }
            AssetJobInput input;
            // 品質段は Snapshot の前に入れる。経路は «その品質で GPU 実体が既にあるか» の判定に使う。
            // ワーカーへ渡す入力 (AssetJobInput)。ここで Snapshot して値のコピーにするのは、ジョブが走る間にメインスレッドが entry を変更・破棄しても、ワーカーがその参照先を読んで壊れないようにするため。
            input.key = entry->key;
            input.quality = entry->requestedQuality;
            std::string error;
            if (!entry->channel->Snapshot(entry->key, input, error)) {
                Fail(*entry, AssetLoadError::NotFound, error.empty() ? "Cannot resolve the reference." : error);
                continue;
            }

            entry->phase = Phase::Decoding;
            ++jobsInFlight;
            // ジョブを executor へ渡す (Engine() では TaskSystem のワーカー)。ラムダが持つのは、すべて値または shared_ptr のコピー。
            //   channel : shared_ptr のコピーなので、ResetForProjectSwitch で台帳から消えてもデコード中は生き続ける。
            //   queue   : 完了キューの shared_ptr。AssetStreamer 自身が先に破棄されても、キューは残るので、ワーカーが解放済みのメモリへ積むことは無い。
            //   attempt / jobEpoch / revision : 戻ったときの照合用 (DrainCompletions 参照)。
            //   input   : move で渡す。投げた後、メインスレッドはこの入力をもう触らない (所有権はワーカーへ移った)。
            executor([channel = entry->channel, queue = completions, entryId = entry->id,
                      attempt = entry->attempt, jobEpoch = epoch, revision = entry->requestedRevision,
                      input = std::move(input)]() {
                Completion completion;
                completion.entryId = entryId;
                completion.attempt = attempt;
                completion.epoch = jobEpoch;
                completion.revision = revision;
                completion.quality = input.quality;
                // ここがワーカーで行う重い処理 (ファイル読み込みとデコード)。IAssetStreamChannel::Decode は、メインスレッドから切り離されて呼ばれるので、共有状態を触らない作りでなければならない。
                completion.result = channel->Decode(input);
                // 結果をキューへ積む。メインスレッドの DrainCompletions と同じミューテックスで守る。
                // ロックの範囲は push_back の 1 行だけ。デコードはロックの外で終わらせてあるので、他のワーカーやメインスレッドを長く待たせない。
                // このロックを解放した時点から結果はメインスレッドが取り出せる。mutex の解放と取得が対になって、デコード結果の書き込みが先に見えることを保証する (happens-before)。
                std::lock_guard lock(queue->mutex);
                queue->items.push_back(std::move(completion));
            });
        }
    }

    /// @brief 常駐量を合計し、解放を試せる (公開済みで利用権が無く動作中でない) エントリを集める。
    /// @param[out] candidates 解放候補。
    /// @return 公開済みの常駐量とデコード済みの CPU 量の合計 [byte]。
    std::uint64_t MeasureResidentAndCollectCandidates(std::vector<Entry*>& candidates)
    {
        std::uint64_t total = 0;
        for (auto& [id, entry] : entries) {
            if (IsPublished(*entry)) {
                total += MeasureResident(*entry);
            }
            if (entry->decoded) {
                total += entry->decoded->CpuBytes();
            }
            if (!IsPublished(*entry) || !entry->leaseIds.empty() || entry->phase != Phase::Idle) {
                continue;
            }
            // 断られたものは一定の間を空けて試し直す (同期 Load の固定が外れていることがある)。
            if (entry->evictionRefused && pumpIndex - entry->evictionRefusedAtPump < kEvictionRetryPumps) {
                continue;
            }
            candidates.push_back(entry.get());
        }
        return total;
    }

    /// @brief 解放候補を LRU 順に解放する。猶予を過ぎたものと、予算超過中の分を解放する。
    /// @param[in,out] candidates 解放候補 (並べ替える)。
    /// @param[in,out] total 常駐量の合計。解放した分を引く。
    void EvictCandidates(std::vector<Entry*>& candidates, std::uint64_t& total)
    {
        std::sort(candidates.begin(), candidates.end(), [](const Entry* a, const Entry* b) {
            if (a->releasedAtPump != b->releasedAtPump) {
                return a->releasedAtPump < b->releasedAtPump;
            }
            return a->id < b->id;
        });

        const std::uint64_t budget = config.residentBudgetBytes;
        for (Entry* entry : candidates) {
            const bool graceExpired = config.evictionGracePumps != 0
                && pumpIndex - entry->releasedAtPump >= config.evictionGracePumps;
            const bool needRoom = budget != 0 && total > budget;
            if (!graceExpired && !needRoom) {
                break;
            }
            const std::uint64_t bytes = MeasureResident(*entry);
            if (!entry->channel->Evict(entry->handle, entry->key)) {
                entry->evictionRefused = true;
                entry->evictionRefusedAtPump = pumpIndex;
                continue;
            }
            total -= (std::min)(total, bytes);
            ++evictions;
            // スロットは経路が返し済み。DropEntry に二重に Free させない。
            entryByHandle.erase(HandleKey{ entry->typeName, entry->handle });
            entry->handle = {};
            DropEntry(*entry);
        }
    }

    /// @brief 任意の高品質表現を落として空きを作る。前の段の作り直しが着地してから次を積む。
    /// @param[in] total 解放後の常駐量の合計。
    /// @param[in] wasOverBudget 前回の判定で予算を超えていたか。
    void AdjustQualityBias(std::uint64_t total, bool wasOverBudget)
    {
        // 前の段の作り直しが着地してから次を積む
        //       (着地前に積むと一気に最低品質まで落ちる)。戻すのは予算の 1/4 を下回ってから:
        //       テクスチャは 1 段戻すと面積が 4 倍になり、それ未満で戻すと超過と回復を往復する。
        const std::uint64_t budget = config.residentBudgetBytes;
        bool qualityWorkInFlight = false;
        for (const auto& [id, entry] : entries) {
            qualityWorkInFlight |= IsPublished(*entry) && entry->phase != Phase::Idle;
        }
        const bool held = pumpIndex - qualityBiasChangedPump >= config.qualityHoldPumps;
        if (overBudget && wasOverBudget && held && !qualityWorkInFlight && qualityBias < 8) {
            ++qualityBias;
            qualityBiasChangedPump = pumpIndex;
        } else if (!overBudget && qualityBias > 0 && held && !qualityWorkInFlight && total < budget / 4) {
            --qualityBias;
            qualityBiasChangedPump = pumpIndex;
        }
    }

    /// @brief 常駐量を数え直し、利用権の無い公開済みアセットを LRU で解放する。
    /// @note 猶予 (evictionGracePumps) を過ぎたものは予算に関係なく解放し、予算超過中は猶予を待たない。
    ///       «解放要求を出しただけ» では空きに数えない: 経路が Evict を受け入れたものだけを引く
    ///       (GPU 実体そのものの返却はバックエンドのフェンス管理が遅らせる)。
    void MeasureAndEvict()
    {
        std::vector<Entry*> candidates;
        std::uint64_t total = MeasureResidentAndCollectCandidates(candidates);
        EvictCandidates(candidates, total);

        const std::uint64_t budget = config.residentBudgetBytes;
        residentBytes = total;
        const bool wasOverBudget = overBudget;
        overBudget = budget != 0 && total > budget;
        if (overBudget && !overBudgetReported) {
            FBZZ_LOG_WARN("AssetStreamer: assets in use alone exceed the resident budget (%llu / %llu bytes). "
                          "Stopping prefetch, lowering quality, and refusing new requests.",
                          static_cast<unsigned long long>(total), static_cast<unsigned long long>(budget));
            overBudgetReported = true;
        }
        if (!overBudget) {
            overBudgetReported = false;
        }
        AdjustQualityBias(total, wasOverBudget);
    }

    /// @brief 希望品質が保持期間を越えて続いたら、公開中の実体を残したままその品質で作り直す。
    /// @brief 短い距離変化で大きな実体を何度も転送し直さないよう、一段の縮小だけ猶予を延ばす。
    bool HoldLargeResident(const Entry& entry, AssetQuality target, std::uint64_t& remainingBytes) const
    {
        if (overBudget || qualityBias != 0 || target != entry.residentQuality + 1) {
            return false;
        }

        // 拡大は通常どおり進める。保持期間は通常の猶予に比例し、設定が 0 なら追加保持もしない。
        constexpr std::uint64_t MAX_EXTRA_HOLD = 600;
        constexpr std::uint64_t HOLD_MULTIPLIER = 20;
        const auto extraHold = (std::min)(MAX_EXTRA_HOLD, HOLD_MULTIPLIER * config.qualityHoldPumps);
        if (pumpIndex - entry.desiredSincePump >= config.qualityHoldPumps + extraHold) {
            return false;
        }

        // 公開済みの実体をそのまま使う。別の品質のコピーを追加で作らない。
        constexpr std::uint64_t LARGE_UPLOAD_BYTES = 16ull * 1024 * 1024;
        const auto bytes = MeasureResident(entry);
        if (bytes < LARGE_UPLOAD_BYTES || bytes > remainingBytes) {
            return false;
        }
        remainingBytes -= bytes;
        return true;
    }

    void UpdateQuality()
    {
        // 常駐予算が無制限のプロジェクトでも、縮小を延期する実体の合計量は制限する。
        constexpr std::uint64_t MAX_HELD_BYTES = 160ull * 1024 * 1024;
        std::uint64_t remainingBytes = MAX_HELD_BYTES;
        for (auto& [id, entry] : entries) {
            if (!IsPublished(*entry) || entry->phase != Phase::Idle || entry->leaseIds.empty()) {
                continue;
            }
            if (!entry->channel->SupportsQuality()) {
                continue;
            }
            const AssetQuality target = EffectiveQuality(*entry);
            if (target == entry->residentQuality) {
                continue;
            }
            // 同じ品質で失敗したら、希望が変わるまで試し直さない。
            if (entry->updateFailed && entry->requestedQuality == target) {
                continue;
            }
            // 予算による上乗せはそれ自体が間隔を空けて動くので、ここでは利用者の希望だけを待つ。
            if (pumpIndex - entry->desiredSincePump < config.qualityHoldPumps) {
                continue;
            }
            if (HoldLargeResident(*entry, target, remainingBytes)) {
                continue;
            }
            entry->requestedQuality = target;
            ++entry->requestedRevision;
            Enqueue(*entry);
        }
    }

    /// @brief 利用権のない資産を明示的に返す。同期固定やほかの GPU 利用者があれば処理中の候補も保つ。
    bool EvictUnleased(Entry& entry)
    {
        if (!entry.leaseIds.empty()) {
            return false;
        }
        if (entry.handle.IsValid() && entry.channel->IsLive(entry.handle)
            && !entry.channel->Evict(entry.handle, entry.key)) {
            return false;
        }

        // 経路がスロットを返した。台帳と転送候補を破棄し、到着が遅れた結果は ID 照合で弾く。
        DropEntry(entry);
        ++evictions;
        return true;
    }

    void DropEntry(Entry& entry)
    {
        AbandonWork(entry);
        ReleaseLeaseList(entry.dependencyLeases);
        for (const std::uint64_t leaseId : entry.leaseIds) {
            leases.erase(leaseId);
        }
        entryByKey.erase(JoinKey(entry.typeName, entry.key));
        if (entry.handle.IsValid()) {
            entryByHandle.erase(HandleKey{ entry.typeName, entry.handle });
        }
        entries.erase(entry.id);
    }
};

AssetStreamer& AssetStreamer::Engine()
{
    // エンジン全体で共有する唯一のストリーマー。ジョブの実行先は TaskSystem のワーカー。
    // 関数内 static の初期化は C++11 以降スレッドセーフ。破棄はプロセス終了時で、そのときまでワーカーが走っていても、ジョブは queue / channel を shared_ptr で持つので解放済みメモリを触らない。
    static AssetStreamer streamer([](std::function<void()> job) {
        // TaskSystem が止まった後 (終了処理中) はその場で実行する。結果は epoch で棄却される。
        // 戻り値の future は使わず捨てる (結果は完了キューで受け取る)。ワーカーが 0 本なのは TaskSystem の停止後 (終了処理中) で、投げても誰も実行しないので、呼んだスレッドでその場で実行する。結果は epoch の不一致で捨てられる。
        if (TaskSystem::WorkerCount() > 0) {
            (void)TaskSystem::Submit(std::move(job));
        }
        else {
            job();
        }
    });
    return streamer;
}

AssetStreamer::AssetStreamer(JobExecutor executor)
    : AssetStreamer(std::move(executor), Config{})
{
}

AssetStreamer::AssetStreamer(JobExecutor executor, Config config)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->executor = std::move(executor);
    m_impl->config = config;
    if (m_impl->config.maxJobsInFlight == 0) {
        m_impl->config.maxJobsInFlight = 1;
    }
    if (m_impl->config.maxUploadsPerPump == 0) {
        m_impl->config.maxUploadsPerPump = 1;
    }
}

/// @note 候補の Discard は呼ばない。静的破棄の時点で ResourceManager は既に無い。
///       GPU 実体を返すのは ResetForProjectSwitch (AssetManager::UnloadAll) の役目。
AssetStreamer::~AssetStreamer() = default;

void AssetStreamer::RegisterChannel(std::shared_ptr<IAssetStreamChannel> channel)
{
    if (!channel) {
        return;
    }
    m_impl->channels[std::string(channel->TypeName())] = std::move(channel);
}

AssetStreamer::RawRequest AssetStreamer::RequestRaw(std::string_view typeName, const std::string& reference,
                                                    const AssetRequestOptions& options)
{
    return m_impl->Request(typeName, reference, options.priority, options.quality, 0);
}

AssetLoadStatus AssetStreamer::GetStatusRaw(std::string_view typeName, RawAssetHandle handle) const
{
    return m_impl->MakeStatus(m_impl->FindByHandle(typeName, handle));
}

AssetLoadStatus AssetStreamer::GetLeaseStatus(std::uint64_t leaseId) const
{
    const auto it = m_impl->leases.find(leaseId);
    return m_impl->MakeStatus(it != m_impl->leases.end() ? m_impl->FindEntry(it->second.entryId) : nullptr);
}

void AssetStreamer::SetLeaseQuality(std::uint64_t leaseId, AssetQuality quality)
{
    const auto it = m_impl->leases.find(leaseId);
    if (it == m_impl->leases.end()) {
        return;
    }
    it->second.quality = quality;
    Impl::Entry* entry = m_impl->FindEntry(it->second.entryId);
    if (!entry) {
        return;
    }
    m_impl->RecomputePriority(*entry);
    // まだ投入していない初回ロードは、待たずにその品質で作る。
    if (!Impl::IsPublished(*entry) && entry->phase == Phase::Queued) {
        entry->requestedQuality = m_impl->EffectiveQuality(*entry);
    }
}

bool AssetStreamer::CompleteNowRaw(std::string_view typeName, RawAssetHandle handle)
{
    Impl::Entry* entry = m_impl->FindByHandle(typeName, handle);
    if (!entry) {
        return false;
    }
    if (Impl::IsPublished(*entry)) {
        return true;
    }
    if (!entry->channel->LoadImmediately(entry->handle, entry->key)) {
        return false;
    }
    ++m_impl->syncLoads;
    // 実行中の非同期結果は attempt の不一致で棄却される。同期ロードは最高品質で作る。
    m_impl->AbandonWork(*entry);
    entry->failed = false;
    entry->canceled = false;
    entry->error = AssetLoadError::None;
    entry->message.clear();
    entry->publishedRevision = entry->requestedRevision;
    entry->residentQuality = 0;
    entry->residentBytes = 0;
    return true;
}

void* AssetStreamer::TryGetRaw(std::string_view typeName, RawAssetHandle handle) const
{
    const Impl::Entry* entry = m_impl->FindByHandle(typeName, handle);
    if (!entry || !Impl::IsPublished(*entry)) {
        return nullptr;
    }
    return entry->channel->Get(handle);
}

bool AssetStreamer::RetryRaw(std::string_view typeName, RawAssetHandle handle)
{
    Impl::Entry* entry = m_impl->FindByHandle(typeName, handle);
    if (!entry) {
        return false;
    }
    if (Impl::IsPublished(*entry)) {
        return entry->updateFailed ? ReloadRaw(typeName, handle) : false;
    }
    if (!entry->failed) {
        return false;
    }
    m_impl->AbandonWork(*entry);
    entry->failed = false;
    entry->error = AssetLoadError::None;
    entry->message.clear();
    m_impl->Enqueue(*entry);
    return true;
}

bool AssetStreamer::ReloadRaw(std::string_view typeName, RawAssetHandle handle)
{
    Impl::Entry* entry = m_impl->FindByHandle(typeName, handle);
    if (!entry || entry->failed || entry->canceled) {
        return false;
    }
    // 実行中の古い候補は revision の不一致で捨てられる。完了順が逆転しても新しい方だけが残る。
    ++entry->requestedRevision;
    entry->decoded.reset();
    m_impl->DiscardCandidate(*entry);
    m_impl->ReleaseLeaseList(entry->pendingDependencyLeases);
    m_impl->Enqueue(*entry);
    return true;
}

void AssetStreamer::ReleaseLease(std::uint64_t leaseId)
{
    m_impl->ReleaseLease(leaseId);
}

bool AssetStreamer::IsTrackedRaw(std::string_view typeName, const std::string& reference) const
{
    const auto channel = m_impl->channels.find(std::string(typeName));
    if (channel == m_impl->channels.end()) {
        return false;
    }
    const auto* entry = m_impl->FindByKey(typeName, channel->second->MakeKey(reference));
    return entry && entry->handle.IsValid() && entry->channel->IsLive(entry->handle);
}

bool AssetStreamer::EvictUnusedRaw(std::string_view typeName, const std::string& reference)
{
    const auto channel = m_impl->channels.find(std::string(typeName));
    if (channel == m_impl->channels.end()) {
        return false;
    }
    Impl::Entry* entry = m_impl->FindByKey(typeName, channel->second->MakeKey(reference));
    if (!entry || !entry->leaseIds.empty() || entry->phase != Phase::Idle) {
        return false;
    }
    const uint64_t bytes = Impl::IsPublished(*entry) ? m_impl->MeasureResident(*entry) : 0;
    if (!m_impl->EvictUnleased(*entry)) {
        return false;
    }
    m_impl->residentBytes -= (std::min)(m_impl->residentBytes, bytes);
    m_impl->overBudget = m_impl->config.residentBudgetBytes != 0
        && m_impl->residentBytes > m_impl->config.residentBudgetBytes;
    if (!m_impl->overBudget) {
        m_impl->overBudgetReported = false;
    }
    return true;
}

void AssetStreamer::SetLeasePriority(std::uint64_t leaseId, AssetPriority priority)
{
    const auto it = m_impl->leases.find(leaseId);
    if (it == m_impl->leases.end()) {
        return;
    }
    it->second.priority = priority;
    if (Impl::Entry* entry = m_impl->FindEntry(it->second.entryId)) {
        m_impl->RecomputePriority(*entry);
    }
}

void AssetStreamer::Pump()
{
    // 毎フレーム 1 回、ストリーミングの状態を進める。
    // 呼ばれるスレッド: メインスレッドのみ。台帳 (entries / leases / channels) はこのスレッドだけが触るので、ロックは要らない。
    // ワーカーとのやり取りは、SubmitJobs (投げる) と DrainCompletions (結果を受け取る) の 2 点だけ。ワーカーが書いた結果は、完了キューの mutex を経由して、この関数の先頭で見える。
    Impl& impl = *m_impl;

    // 前回までのジョブ結果を回収し、依存の揃ったアセットを今回の転送枠に載せる。
    impl.uploadedBytesLastPump = 0;
    impl.uploadsThisPump = 0;
    impl.DrainCompletions();
    impl.AdvanceDependencies();
    impl.SubmitUploads();
    impl.PublishCompletedUploads();

    // 公開で依存が揃った親を同じ Pump のうちに進める。転送の件数・バイト予算は 1 回目と共有する。
    impl.AdvanceDependencies();
    impl.SubmitUploads();
    impl.PublishCompletedUploads();

    // 公開を終えてから数える。数えた結果で先読みの延期と品質の上乗せが決まる。
    impl.MeasureAndEvict();
    impl.UpdateQuality();
    impl.SubmitJobs();
    impl.SubmitQueuedUploads();
    ++impl.pumpIndex;
}

void AssetStreamer::PublishReady()
{
    // 描画の記録を始める直前に、Pump で延ばした公開だけを済ませる。呼ばれるスレッド: メインスレッド。
    // 新しい仕事は投入しない。予算と優先度の計算は Pump だけが行う。
    m_impl->PublishCompletedUploads(true);
    m_impl->SubmitQueuedUploads();
}

void AssetStreamer::Configure(const Config& config)
{
    m_impl->config = config;
    if (m_impl->config.maxJobsInFlight == 0) {
        m_impl->config.maxJobsInFlight = 1;
    }
    if (m_impl->config.maxUploadsPerPump == 0) {
        m_impl->config.maxUploadsPerPump = 1;
    }
}

void AssetStreamer::BeginTransientSession()
{
    if (m_impl->firstTransientEntryId == 0) {
        m_impl->firstTransientEntryId = m_impl->nextEntryId;
    }
}

void AssetStreamer::EndTransientSession()
{
    Impl& impl = *m_impl;
    const auto first = std::exchange(impl.firstTransientEntryId, 0);
    if (first == 0 || first == impl.nextEntryId) {
        return;
    }

    // 破棄すると台帳自体が変わるので、先に新しい ID だけを集める。
    std::vector<std::uint64_t> candidates;
    for (const auto& [id, entry] : impl.entries) {
        if (id >= first) {
            candidates.push_back(id);
        }
    }

    // 親を返すと子の最後の利用権が外れる。列挙順が子から親でも、残った依存先を再確認する。
    // 同期固定や経路側の拒否は再試行せず、外部の利用権が残るものにも触れない。
    bool released = false;
    do {
        released = false;
        std::erase_if(candidates, [&](std::uint64_t id) {
            Impl::Entry* entry = impl.FindEntry(id);
            if (!entry) {
                return true;
            }
            if (!entry->leaseIds.empty()) {
                return false;
            }
            if (impl.EvictUnleased(*entry)) {
                released = true;
            }
            return true;
        });
    } while (released && !candidates.empty());

    // 同期完了分や破棄した候補の CPU データも含め、次の Pump を待たずに常駐量を更新する。
    std::vector<Impl::Entry*> unused;
    impl.residentBytes = impl.MeasureResidentAndCollectCandidates(unused);
    impl.overBudget = impl.config.residentBudgetBytes != 0 && impl.residentBytes > impl.config.residentBudgetBytes;
    if (!impl.overBudget) {
        impl.overBudgetReported = false;
    }
}

void AssetStreamer::ResetForProjectSwitch()
{
    // プロジェクトを切り替えるときに、台帳を空にする。呼ばれるスレッド: メインスレッド。
    // ワーカーで走っているデコードは止められない。そこで世代 (epoch) を進めて「今走っているジョブの結果は古い」と印を付け、台帳を空にする。
    // 走っているジョブは完了キューへ結果を積むが、次の DrainCompletions が epoch の不一致で捨てる。ジョブが持つ channel / queue は shared_ptr なので、台帳が消えても安全に走りきれる。
    Impl& impl = *m_impl;
    // 受付を止めてから epoch を進める。実行中ジョブは走りきって完了キューへ積むが、epoch が
    //       一致しないので次の Pump で捨てられる (jobsInFlight はそこで戻る)。
    ++impl.epoch;
    impl.firstTransientEntryId = 0;
    for (auto& [id, entry] : impl.entries) {
        impl.DiscardCandidate(*entry);
    }
    impl.entries.clear();
    impl.entryByKey.clear();
    impl.entryByHandle.clear();
    impl.leases.clear();
    impl.channels.clear();
    impl.reportedSyncMisses.clear();
}

void AssetStreamer::NotifySyncFilled(std::string_view typeName, const std::string& key)
{
    Impl::Entry* entry = m_impl->FindByKey(typeName, key);
    if (!entry) {
        return;
    }
    if (Impl::IsPublished(*entry)) {
        return;
    }

    ++m_impl->syncMisses;
    if (m_impl->reportedSyncMisses.insert(JoinKey(typeName, key)).second) {
        FBZZ_LOG_WARN("AssetStreamer: reloaded an asset that was loading asynchronously without waiting for it in a synchronous Load [%s]",
                      key.c_str());
    }

    // 同期ロードが用意した実体を公開版とし、競合する非同期投入を無効化する。
    m_impl->AbandonWork(*entry);
    entry->failed = false;
    entry->canceled = false;
    entry->error = AssetLoadError::None;
    entry->message.clear();
    entry->publishedRevision = entry->requestedRevision;
}

void AssetStreamer::NotifyUnloaded(std::string_view typeName, const std::string& key)
{
    if (Impl::Entry* entry = m_impl->FindByKey(typeName, key)) {
        // スロットは同期 Unload 側が返し済み。二重に Free しないよう先に外す。
        m_impl->entryByHandle.erase(HandleKey{ entry->typeName, entry->handle });
        entry->handle = {};
        m_impl->DropEntry(*entry);
    }
}

AssetStreamer::Stats AssetStreamer::GetStats() const
{
    const Impl& impl = *m_impl;
    Stats stats;
    stats.entries = static_cast<std::uint32_t>(impl.entries.size());
    stats.jobsInFlight = impl.jobsInFlight;
    stats.staleCompletionsDropped = impl.staleCompletionsDropped;
    stats.syncMisses = impl.syncMisses;
    stats.syncLoads = impl.syncLoads;
    stats.uploadedBytesLastPump = impl.uploadedBytesLastPump;
    stats.residentBytes = impl.residentBytes;
    stats.evictions = impl.evictions;
    stats.deferredPrefetches = impl.deferredPrefetches;
    stats.qualityBias = impl.qualityBias;
    stats.overBudget = impl.overBudget;
    for (const auto& [id, entry] : impl.entries) {
        switch (Impl::StateOf(*entry)) {
        case AssetLoadState::Queued:
            ++stats.queued;
            break;
        case AssetLoadState::WaitingDependencies:
            ++stats.waitingDependencies;
            break;
        case AssetLoadState::UploadQueued:
        case AssetLoadState::Uploading:
            ++stats.uploading;
            break;
        case AssetLoadState::Ready:
            ++stats.ready;
            break;
        case AssetLoadState::Failed:
            ++stats.failed;
            break;
        default:
            break;
        }
        if (entry->decoded) {
            stats.decodedBytesHeld += entry->decoded->CpuBytes();
        }
    }
    return stats;
}

} // namespace fbzz::asset
